#!/usr/bin/env python3
"""VMware + UEFI + E1000 gates for the Etapa 8 signed A/B update cycle.

Creates a scratch UEFI VM, installs the official ISO on a blank disk, then drives
two complete signed update cycles across four power cycles:

  boot 1  provider ready -> signed fetch -> verified download -> apply -> reboot
  boot 2  loader spent the attempt -> confirm health -> apply cycle two -> reboot
  boot 3  attempt spent and deliberately NOT confirmed -> reboot
  boot 4  loader restored the confirmed slot; the updater reports the rollback

Runs with Windows Python (vmrun + vmware-vdiskmanager + a named-pipe COM1), and
reuses the console, redaction and evidence discipline of the installer wizard
gate. The behavioural assertions come from smoke_x64_update_ab_flow so this gate
and the QEMU pre-flight can never disagree.

The default mode is the hermetic lab gate and requires a kernel built with
CAPYOS_UPDATE_LAB_TRUST_KEY_HEX. ``--production`` instead installs a released
predecessor ISO, verifies already-published materials without a private key and
drives the guest through GitHub's public Latest route. Production deliberately
executes rollback before confirmation: once the candidate is confirmed, its
runtime version equals latest.ini and anti-downgrade correctly forbids applying
the same release a second time.
"""

from __future__ import annotations

import argparse
import hashlib
import ipaddress
import os
import re
import shutil
import subprocess
import sys
import uuid
from itertools import chain
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO_ROOT / "tools" / "scripts"))

from smoke_x64_auth import (  # noqa: E402  (sys.path tweak above)
    complete_iso_install,
    login,
    maybe_run_first_boot_setup,
)
from smoke_x64_helpers import (  # noqa: E402
    ensure_shell_after_login,
    run_cmd,
    trigger_poweroff,
    trigger_reboot,
)
from smoke_x64_qemu_update_ab import build_signed_material  # noqa: E402
from smoke_x64_migration import prepare_bridge_material, configure_bridge_route  # noqa: E402
from smoke_x64_offline_recovery import recover_vmware_copy  # noqa: E402
from smoke_x64_update_ab_contract import (  # noqa: E402
    EVIDENCE_FORMAT,
    LAB_BANNER,
    PRODUCTION_CYCLE_ORDER,
    PRODUCTION_EVIDENCE_FORMAT,
    PRODUCTION_MIGRATION_EVIDENCE_FORMAT,
    PRODUCTION_OFFLINE_EVIDENCE_FORMAT,
    PRODUCTION_TRUST_ANCHOR,
    TRACK,
    TRUST_ANCHOR,
    channel_extended_from_version_yaml,
    compare_update_versions,
    manifest_url,
    payload_url,
    release_tag_from_version_yaml,
    render_evidence,
    render_production_evidence,
    render_update_ab_vmx,
    sanitize_public_text,
    stable_runtime_identity_marker,
    validate_evidence,
    validate_production_evidence,
)
from smoke_x64_update_ab_flow import (  # noqa: E402
    DOWNLOAD_OK,
    assert_armed_attempt_state,
    assert_attempt_pending,
    assert_equal_release_refused,
    assert_http_endpoint_reachable,
    assert_provider_ready,
    assert_rollback_reported,
    assert_slot_state,
    confirm_boot_health,
    reapply_cached_update_after_rollback,
    require_boot_attempt,
    restage_and_arm_update,
    stage_and_arm_update,
    start_local_http_server,
)
from smoke_x64_vmware_installer import (  # noqa: E402
    create_vmdk,
    extract_recovery_key,
    start_console,
    write_vmx,
)
from smoke_x64_session import text_contains_pattern  # noqa: E402
from update_ab_lab_config import vmnet_host_address  # noqa: E402
from update_manifest_common import (  # noqa: E402
    PINNED_PUBLIC_KEY_HEX,
    ensure_regular_file,
    normalize_public_key_hex,
    parse_manifest,
    payload_metadata,
    verify_signature,
)

PRODUCTION_SOURCE = "github:henriquefarisco/CapyOS"


def default_vmware_program_data() -> Path:
    if os.name == "nt":
        return Path(os.environ.get("ProgramData", r"C:\ProgramData")) / "VMware"
    if Path("/etc/vmware/networking").is_file():
        return Path("/etc/vmware")
    return Path("/mnt/c/ProgramData/VMware")


def _default_vmware_bin(name: str) -> Path:
    if os.name == "nt":
        return Path(r"C:\Program Files\VMware\VMware Workstation") / f"{name}.exe"
    discovered = shutil.which(name)
    if discovered:
        return Path(discovered)
    return Path("/usr/bin") / name


VMWARE_PROGRAM_DATA = default_vmware_program_data()


def default_openssl() -> str:
    discovered = shutil.which("openssl")
    if discovered:
        return discovered
    if os.name == "nt":
        git_openssl = Path(r"C:\Program Files\Git\usr\bin\openssl.exe")
        if git_openssl.is_file():
            return str(git_openssl)
    return "openssl"


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--iso", required=True, type=Path)
    parser.add_argument(
        "--vmrun",
        type=Path,
        default=_default_vmware_bin("vmrun"),
    )
    parser.add_argument(
        "--vdiskmanager",
        type=Path,
        default=_default_vmware_bin("vmware-vdiskmanager"),
    )
    parser.add_argument("--work-root", default="build/ci/vmware-update-ab", type=Path)
    parser.add_argument(
        "--evidence", default="build/ci/update-ab-vmware-evidence.manifest", type=Path
    )
    parser.add_argument("--target-size", default="2GB")
    parser.add_argument("--step-timeout", type=float, default=240.0)
    parser.add_argument("--user", default="admin")
    parser.add_argument("--password", default="vmware-update-ab-pass")
    parser.add_argument("--production", action="store_true")
    parser.add_argument("--private-key", type=Path)
    parser.add_argument("--expected-public-key-hex")
    parser.add_argument("--current-version", required=True)
    parser.add_argument("--published-at")
    parser.add_argument("--payload", default="build/capyos64.bin")
    parser.add_argument("--host")
    parser.add_argument("--http-port", type=int, default=18083)
    parser.add_argument("--www-root", default="build/ci/update-ab/www", type=Path)
    parser.add_argument("--production-manifest", type=Path)
    parser.add_argument("--production-payload", type=Path)
    parser.add_argument("--production-bridge-manifest", type=Path)
    parser.add_argument("--production-bridge-payload", type=Path)
    parser.add_argument("--production-bridge-version")
    parser.add_argument("--offline-recovery-wsl", help="WSL distribution for signed offline bootstrap")
    parser.add_argument("--expected-iso-sha256")
    parser.add_argument("--vmnet", default="VMnet8")
    nat_default = (
        VMWARE_PROGRAM_DATA / "vmnet8" / "nat" / "nat.conf"
        if (VMWARE_PROGRAM_DATA / "vmnet8" / "nat" / "nat.conf").is_file()
        else VMWARE_PROGRAM_DATA / "vmnetnat.conf"
    )
    dhcp_default = (
        VMWARE_PROGRAM_DATA / "vmnet8" / "dhcpd" / "dhcpd.conf"
        if (VMWARE_PROGRAM_DATA / "vmnet8" / "dhcpd" / "dhcpd.conf").is_file()
        else VMWARE_PROGRAM_DATA / "vmnetdhcp.conf"
    )
    parser.add_argument(
        "--vmnet-nat-config",
        type=Path,
        default=nat_default,
    )
    parser.add_argument(
        "--vmnet-dhcp-config",
        type=Path,
        default=dhcp_default,
    )
    parser.add_argument(
        "--production-dns",
        default="8.26.56.26",
        help=(
            "DNS resolver used by the released predecessor; TLS hostname/peer "
            "and Ed25519 manifest verification remain mandatory"
        ),
    )
    parser.add_argument("--openssl", default=default_openssl())
    parser.add_argument("--keep-vm", action="store_true")
    parser.add_argument("--verbose", action="store_true")
    return parser.parse_args()


def login_shell(args: argparse.Namespace, console) -> None:
    mode = login(
        console, args.step_timeout, args.user, args.password, allow_desktop=True
    )
    ensure_shell_after_login(console, args.step_timeout, mode)


def sync_and_reboot(args: argparse.Namespace, console) -> None:
    run_cmd(console, "do-sync", args.step_timeout, expect_optional=True)
    if not trigger_reboot(console, args.step_timeout * 2):
        raise RuntimeError("shutdown-reboot did not end the VMware boot phase")


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def read_vmx_generated_mac(vmx_path: Path) -> str:
    """Return the normalized E1000 identity assigned by VMware."""
    key = "ethernet0.generatedaddress"
    for raw_line in vmx_path.read_text(encoding="utf-8", errors="strict").splitlines():
        name, separator, raw_value = raw_line.partition("=")
        if separator and name.strip().lower() == key:
            value = raw_value.strip().strip('"').upper()
            octets = value.split(":")
            if len(octets) != 6 or any(
                len(octet) != 2
                or any(char not in "0123456789ABCDEF" for char in octet)
                for octet in octets
            ):
                raise RuntimeError(
                    f"VMware wrote an invalid ethernet0.generatedAddress: {value!r}"
                )
            if int(octets[0], 16) & 1:
                raise RuntimeError("VMware generated a multicast station address")
            return value
    raise RuntimeError("VMware did not persist ethernet0.generatedAddress")


def assert_boot_reported_vmx_mac(text: str, expected_mac: str) -> None:
    """Bind the guest boot diagnostic to VMware's generated station address."""
    if not text_contains_pattern(text, expected_mac, ignore_line_breaks=True):
        raise RuntimeError(
            "production boot did not report the VMware station address "
            f"{expected_mac!r}"
        )


def assert_guest_uses_vmx_mac(console, timeout: float, vmx_path: Path) -> None:
    expected_mac = read_vmx_generated_mac(vmx_path)
    assert_boot_reported_vmx_mac(console.text(), expected_mac)
    run_cmd(
        console,
        "net-status",
        timeout,
        expect="driver=e1000 mode=dhcp detected=yes runtime=ready ready=yes",
        expect_ignore_line_breaks=True,
    )


def validate_production_network_profile(
    address: str, mask: str, gateway: str, dns: str
) -> dict[str, str]:
    try:
        interface = ipaddress.IPv4Interface(f"{address}/{mask}")
        gateway_ip = ipaddress.IPv4Address(gateway)
        dns_ip = ipaddress.IPv4Address(dns)
    except (ipaddress.AddressValueError, ipaddress.NetmaskValueError) as exc:
        raise ValueError(f"invalid production VMware IPv4 profile: {exc}") from exc
    network = interface.network
    if interface.ip in (network.network_address, network.broadcast_address):
        raise ValueError("production VMware guest address is not usable")
    if gateway_ip not in network or gateway_ip in (
        network.network_address,
        network.broadcast_address,
        interface.ip,
    ):
        raise ValueError("production VMware gateway is not a distinct usable address")
    if (
        dns_ip.is_unspecified
        or dns_ip.is_multicast
        or dns_ip.is_loopback
        or dns_ip.is_reserved
        or (
            dns_ip in network
            and dns_ip in (network.network_address, network.broadcast_address)
        )
    ):
        raise ValueError("production VMware DNS address is not usable")
    return {
        "address": str(interface.ip),
        "mask": str(network.netmask),
        "gateway": str(gateway_ip),
        "dns": str(dns_ip),
    }


def production_network_from_vmware_configs(
    nat_text: str, dhcp_text: str, vmnet: str, host_address: str
) -> dict[str, str]:
    host_sections = re.findall(
        r"(?ims)^\s*\[host\]\s*(.*?)(?=^\s*\[|\Z)", nat_text
    )
    if len(host_sections) != 1:
        raise ValueError("VMware NAT config must contain exactly one [host] section")
    nat_ip_values = re.findall(
        r"(?im)^\s*ip\s*=\s*([^\s#]+)", host_sections[0]
    )
    device_values = re.findall(
        r"(?im)^\s*device\s*=\s*([^\s#]+)", host_sections[0]
    )
    if len(nat_ip_values) != 1 or len(device_values) != 1:
        raise ValueError("VMware NAT [host] must define ip and device exactly once")
    if device_values[0].lower() != vmnet.lower():
        raise ValueError(
            f"VMware NAT config targets {device_values[0]!r}, not {vmnet!r}"
        )
    try:
        gateway_interface = ipaddress.IPv4Interface(nat_ip_values[0])
        host_ip = ipaddress.IPv4Address(host_address)
    except (ipaddress.AddressValueError, ipaddress.NetmaskValueError) as exc:
        raise ValueError(f"invalid VMware NAT address: {exc}") from exc
    network = gateway_interface.network
    if not 20 <= network.prefixlen <= 30:
        raise ValueError("VMware NAT subnet prefix must be between /20 and /30")
    if host_ip not in network or host_ip in (
        network.network_address,
        network.broadcast_address,
        gateway_interface.ip,
    ):
        raise ValueError("VMware host adapter is not a distinct usable NAT address")
    if gateway_interface.ip in (network.network_address, network.broadcast_address):
        raise ValueError("VMware NAT gateway is not a usable address")

    subnet_pattern = re.compile(
        r"(?ims)^\s*subnet\s+([^\s]+)\s+netmask\s+([^\s]+)\s*\{"
        r"(.*?)^\s*\}"
    )
    matching_subnets = []
    for match in subnet_pattern.finditer(dhcp_text):
        try:
            candidate_network = ipaddress.IPv4Network(
                f"{match.group(1)}/{match.group(2)}", strict=True
            )
        except (ipaddress.AddressValueError, ipaddress.NetmaskValueError):
            continue
        if candidate_network == network:
            matching_subnets.append(match.group(3))
    if len(matching_subnets) != 1:
        raise ValueError(
            "VMware DHCP config must contain exactly one matching NAT subnet"
        )
    subnet_body = matching_subnets[0]

    raw_ranges = re.findall(
        r"(?im)^\s*range\s+([^\s;]+)\s+([^\s;]+)\s*;", subnet_body
    )
    if not raw_ranges:
        raise ValueError("VMware DHCP subnet omits its dynamic range")
    dhcp_ranges = []
    for raw_start, raw_end in raw_ranges:
        try:
            start = ipaddress.IPv4Address(raw_start)
            end = ipaddress.IPv4Address(raw_end)
        except ipaddress.AddressValueError as exc:
            raise ValueError(f"invalid VMware DHCP range: {exc}") from exc
        if start not in network or end not in network or int(start) > int(end):
            raise ValueError("VMware DHCP range is outside the NAT subnet")
        dhcp_ranges.append((start, end))

    router_values = re.findall(
        r"(?im)^\s*option\s+routers\s+([^;]+);", subnet_body
    )
    if len(router_values) != 1:
        raise ValueError("VMware DHCP subnet must define routers exactly once")
    router_tokens = router_values[0].replace(",", " ").split()
    if len(router_tokens) != 1:
        raise ValueError("VMware DHCP subnet must define exactly one router")
    try:
        dhcp_router = ipaddress.IPv4Address(router_tokens[0])
    except ipaddress.AddressValueError as exc:
        raise ValueError(f"invalid VMware DHCP router: {exc}") from exc
    if dhcp_router != gateway_interface.ip:
        raise ValueError("VMware DHCP router differs from the NAT gateway")

    dns_values = re.findall(
        r"(?im)^\s*option\s+domain-name-servers\s+([^;]+);", subnet_body
    )
    if len(dns_values) != 1:
        raise ValueError(
            "VMware DHCP subnet must define domain-name-servers exactly once"
        )
    try:
        dhcp_dns = {
            ipaddress.IPv4Address(token)
            for token in dns_values[0].replace(",", " ").split()
        }
    except ipaddress.AddressValueError as exc:
        raise ValueError(f"invalid VMware DHCP DNS address: {exc}") from exc
    if gateway_interface.ip not in dhcp_dns:
        raise ValueError("VMware NAT gateway is not a declared DHCP DNS server")

    fixed_addresses = set()
    for fixed_value in re.findall(
        r"(?im)^\s*fixed-address\s+([^;]+);", dhcp_text
    ):
        tokens = fixed_value.replace(",", " ").split()
        if not tokens:
            raise ValueError("VMware DHCP fixed-address reservation is empty")
        try:
            fixed_addresses.update(ipaddress.IPv4Address(token) for token in tokens)
        except ipaddress.AddressValueError as exc:
            raise ValueError(f"invalid VMware DHCP fixed address: {exc}") from exc

    preferred = ipaddress.IPv4Address(int(network.network_address) + 15)
    selected = None
    for candidate in chain((preferred,), network.hosts()):
        if candidate not in network:
            continue
        if candidate in (gateway_interface.ip, host_ip) or candidate in fixed_addresses:
            continue
        if any(int(start) <= int(candidate) <= int(end) for start, end in dhcp_ranges):
            continue
        if candidate in (network.network_address, network.broadcast_address):
            continue
        selected = candidate
        break
    if selected is None:
        raise ValueError("VMware NAT subnet has no safe static guest address")
    return validate_production_network_profile(
        str(selected),
        str(network.netmask),
        str(gateway_interface.ip),
        str(gateway_interface.ip),
    )


def discover_production_vmware_network(args: argparse.Namespace) -> dict[str, str]:
    nat_text = args.vmnet_nat_config.read_text(encoding="utf-8", errors="strict")
    dhcp_text = args.vmnet_dhcp_config.read_text(
        encoding="utf-8", errors="strict"
    )
    completed = subprocess.run(
        ["ipconfig.exe"],
        check=True,
        capture_output=True,
        text=True,
        errors="replace",
    )
    host_address = vmnet_host_address(completed.stdout, args.vmnet)
    discovered = production_network_from_vmware_configs(
        nat_text, dhcp_text, args.vmnet, host_address
    )
    return validate_production_network_profile(
        discovered["address"],
        discovered["mask"],
        discovered["gateway"],
        args.production_dns,
    )


def configure_production_vmware_network(
    console, timeout: float, profile: dict[str, str]
) -> None:
    command = (
        f"net-set {profile['address']} {profile['mask']} "
        f"{profile['gateway']} {profile['dns']}"
    )
    expected = (
        f"ipv4={profile['address']} mask={profile['mask']} "
        f"gw={profile['gateway']} dns={profile['dns']}"
    )
    marker = console.marker()
    run_cmd(
        console,
        command,
        timeout,
        expect=expected,
        expect_ignore_line_breaks=True,
    )
    output = console.text_since(marker)
    for warning in (
        "Warning: could not save to /system/config.ini.",
        "Aviso: no fue posible guardar en /system/config.ini.",
        "Aviso: nao foi possivel salvar em /system/config.ini.",
    ):
        if warning in output:
            raise RuntimeError("production VMware static network was not persisted")
    if not text_contains_pattern(
        output,
        "driver=e1000 mode=static detected=yes runtime=ready ready=yes",
        ignore_line_breaks=True,
    ):
        raise RuntimeError("production VMware network did not enter static mode")
    assert_production_vmware_network_persisted(console, timeout, profile)


def assert_production_vmware_network_persisted(
    console, timeout: float, profile: dict[str, str]
) -> None:
    runtime_driver = "driver=e1000 mode=static detected=yes runtime=ready ready=yes"
    runtime_ipv4 = (
        f"ipv4={profile['address']} mask={profile['mask']} "
        f"gw={profile['gateway']} dns={profile['dns']}"
    )
    marker = console.marker()
    run_cmd(
        console,
        "net-status",
        timeout,
        expect=runtime_ipv4,
        expect_ignore_line_breaks=True,
    )
    runtime_output = console.text_since(marker).replace("\r", "").replace("\n", "")
    driver_matches = re.findall(
        re.escape(runtime_driver) + r"(?=(?:mac=|dhcp=))", runtime_output
    )
    ipv4_matches = re.findall(re.escape(runtime_ipv4) + r"(?=arp_entries=)", runtime_output)
    if len(driver_matches) != 1 or len(ipv4_matches) != 1:
        raise RuntimeError(
            "production VMware runtime did not restore the persisted static network"
        )

    marker = console.marker()
    run_cmd(
        console,
        "print-file /system/config.ini",
        timeout,
        expect="network_mode=static",
    )
    output = console.text_since(marker)
    expected = {
        "network_mode": "static",
        "ipv4": profile["address"],
        "mask": profile["mask"],
        "gateway": profile["gateway"],
        "dns": profile["dns"],
    }
    observed = {}
    for raw_line in output.splitlines():
        key, separator, value = raw_line.strip().partition("=")
        if not separator or key not in expected:
            continue
        if key in observed:
            raise RuntimeError(
                f"production VMware config contains duplicate {key!r}"
            )
        observed[key] = value
    mismatched = [
        f"{key}={expected_value}"
        for key, expected_value in expected.items()
        if observed.get(key) != expected_value
    ]
    if mismatched:
        raise RuntimeError(
            "production VMware static network persistence mismatch: "
            + ", ".join(mismatched)
        )


def verify_production_public_route(console, timeout: float, endpoint: str) -> None:
    run_cmd(
        console,
        "net-resolve github.com",
        timeout,
        expect="name=github.com ipv4=",
    )
    assert_http_endpoint_reachable(console, timeout, endpoint, attempts=3)


def collect_restage_failure_diagnostics(
    console, timeout: float, payload_endpoint: str
) -> None:
    """Preserve transport state and test one clean retry after a restage failure."""
    checks = (
        ("update status", "update-status", "summary=payload download failed"),
        ("network status", "net-status", "runtime=ready ready=yes"),
        (
            "direct payload fetch",
            f"net-fetch {payload_endpoint}",
            "status=200",
        ),
        (
            "payload retry",
            "update-download-payload",
            DOWNLOAD_OK,
        ),
    )
    for label, command, expected in checks:
        try:
            run_cmd(console, command, timeout * 8, expect=expected)
            print(f"[diag] {label}: passed")
        except Exception as exc:  # noqa: BLE001 - preserve every diagnostic
            print(f"[diag] {label}: {type(exc).__name__}: {exc}")


def normalize_sha256_hex(value: str, label: str) -> str:
    normalized = value.strip().lower()
    if len(normalized) != 64 or any(
        char not in "0123456789abcdef" for char in normalized
    ):
        raise ValueError(f"{label} must be lower-case or upper-case hex64")
    return normalized


def public_manifest_url(source: str) -> str:
    prefix = "github:"
    if not source.startswith(prefix):
        raise ValueError(f"unsupported production source: {source!r}")
    return (
        f"https://github.com/{source[len(prefix):]}"
        "/releases/latest/download/latest.ini"
    )


def require_lab_arguments(args: argparse.Namespace) -> None:
    missing = [
        name
        for name in ("private_key", "expected_public_key_hex", "published_at", "host")
        if not getattr(args, name)
    ]
    if missing:
        required = ", ".join("--" + name.replace("_", "-") for name in missing)
        raise ValueError(f"lab gate requires: {required}")
    if any(
        value is not None
        for value in (
            args.production_manifest,
            args.production_payload,
        )
    ):
        raise ValueError("production material arguments require --production")


def prepare_production_material(args: argparse.Namespace) -> dict[str, str]:
    if args.private_key is not None:
        raise ValueError("production gate refuses --private-key")
    if args.host is not None or args.published_at is not None:
        raise ValueError("production gate refuses lab host/published-at arguments")
    if not args.expected_iso_sha256:
        raise ValueError("production gate requires --expected-iso-sha256")
    missing = [
        name
        for name in (
            "production_manifest",
            "production_payload",
        )
        if getattr(args, name) is None
    ]
    if missing:
        raise ValueError(
            "production gate requires: "
            + ", ".join("--" + name.replace("_", "-") for name in missing)
        )

    manifest_path = args.production_manifest.resolve()
    payload_path = args.production_payload.resolve()
    ensure_regular_file(manifest_path, "production manifest")
    ensure_regular_file(payload_path, "production payload")

    expected_public_hex = normalize_public_key_hex(PINNED_PUBLIC_KEY_HEX)
    if args.expected_public_key_hex and normalize_public_key_hex(
        args.expected_public_key_hex
    ) != expected_public_hex:
        raise ValueError("production gate refuses an update trust-key override")
    actual_public = bytes.fromhex(expected_public_hex)

    fields, signed = parse_manifest(manifest_path.read_bytes())
    verify_signature(
        args.openssl,
        actual_public,
        signed,
        bytes.fromhex(fields["signature_ed25519"]),
    )
    if fields["channel"] != "stable" or fields["branch"] != "main":
        raise ValueError("production manifest must select stable/main")
    if fields["source"] != PRODUCTION_SOURCE:
        raise ValueError(
            f"production source mismatch: {fields['source']!r}"
        )

    repo_version = channel_extended_from_version_yaml(
        (REPO_ROOT / "VERSION.yaml").read_text(
            encoding="utf-8", errors="strict"
        ),
        "stable",
    )
    version = fields["available_version"]
    if version != repo_version:
        raise ValueError(
            f"published version {version!r} does not match checkout {repo_version!r}"
        )
    if compare_update_versions(version, args.current_version) <= 0:
        raise ValueError(
            "published production manifest is not newer than the predecessor"
        )

    size, digest = payload_metadata(payload_path)
    if str(size) != fields.get("payload_size"):
        raise ValueError("production payload size does not match latest.ini")
    if digest != fields["payload_sha256"].lower():
        raise ValueError("production payload SHA-256 does not match latest.ini")

    expected_payload_url = (
        f"https://github.com/{PRODUCTION_SOURCE[len('github:'):]}"
        f"/releases/download/v{version}/capyos64.bin"
    )
    if fields["payload_url"] != expected_payload_url:
        raise ValueError("production payload URL is not the immutable release asset")
    return {
        "release_tag": f"v{version}",
        "version": version,
        "manifest_url": public_manifest_url(fields["source"]),
        "payload_url": fields["payload_url"],
        "payload_size": str(size),
        "payload_sha256": digest,
        "trust_public_key": expected_public_hex,
        "expected_iso_sha256": normalize_sha256_hex(
            args.expected_iso_sha256, "expected predecessor ISO SHA-256"
        ),
    }


def assert_production_runtime(console, timeout: float, expected_version: str) -> None:
    if LAB_BANNER in console.text():
        raise RuntimeError("production boot exposed the lab trust override banner")
    marker = stable_runtime_identity_marker(expected_version)
    run_cmd(
        console,
        "print-version",
        timeout,
        expect=marker,
        expect_ignore_line_breaks=True,
    )
    if LAB_BANNER in console.text():
        raise RuntimeError("production boot exposed the lab trust override banner")


def main() -> int:
    args = parse_args()

    safe_root = (REPO_ROOT / "build" / "ci").resolve()
    work_root = (REPO_ROOT / args.work_root).resolve()
    evidence_path = (REPO_ROOT / args.evidence).resolve()
    www_root = (REPO_ROOT / args.www_root).resolve()
    for path in (work_root, evidence_path):
        if safe_root not in path.parents and path != safe_root:
            print(f"[err] VMware gate path must stay under {safe_root}: {path}",
                  file=sys.stderr)
            return 2
    args.iso = args.iso.resolve()
    if not args.iso.is_file():
        print(f"[err] ISO not found: {args.iso}", file=sys.stderr)
        return 2

    production_network = None
    bridge_material = None
    offline_evidence = None
    offline_original = None
    try:
        if args.production:
            material = prepare_production_material(args)
            bridge_material = prepare_bridge_material(args, material)
            if args.offline_recovery_wsl and not bridge_material:
                raise ValueError("offline recovery requires the production signed bridge bundle")
            production_network = discover_production_vmware_network(args)
        else:
            if args.offline_recovery_wsl:
                raise ValueError("offline recovery is production only")
            require_lab_arguments(args)
            prepare_bridge_material(args, None)
        boot_media_sha256 = sha256_file(args.iso)
        if (
            args.production
            and boot_media_sha256 != material["expected_iso_sha256"]
        ):
            raise ValueError(
                "predecessor ISO SHA-256 does not match the published-byte pin"
            )
    except Exception as exc:  # noqa: BLE001 - report invalid input uniformly
        print(
            f"[err] VMware signed A/B update gate preflight failed: "
            f"{type(exc).__name__}: {exc}",
            file=sys.stderr,
        )
        return 2

    run_id = uuid.uuid4().hex[:12]
    run_root = work_root / run_id
    run_root.mkdir(parents=True, exist_ok=False)
    pipe_name = f"capyos-update-ab-{run_id}" if os.name == "nt" else f"/tmp/capyos-update-ab-{run_id}.sock"
    logs = {
        phase: safe_root / f"smoke_x64_vmware_update_ab_{run_id}.{phase}.log"
        for phase in ("installer", "boot1", "boot1b", "bridge", "boot2", "boot3", "boot4")
    }
    vmx_path = run_root / "capyos-update-ab.vmx"
    http_server = None
    recovery_key = ""
    completed = False
    try:
        if args.production:
            release_tag = material["release_tag"]
            version = material["version"]
            manifest_endpoint = material["manifest_url"]
            payload_endpoint = material["payload_url"]
            digest = material["payload_sha256"]
            size = int(material["payload_size"])
            print(
                "[info] production materials verified without a private key; "
                f"guest fetches {manifest_endpoint}"
            )
            print(
                "[info] production guest network derived from "
                f"{args.vmnet}: {production_network['address']}/"
                f"{ipaddress.IPv4Network('0.0.0.0/' + production_network['mask']).prefixlen} "
                f"gateway={production_network['gateway']} "
                f"dns={production_network['dns']}"
            )
        else:
            release_tag = release_tag_from_version_yaml(
                (REPO_ROOT / "VERSION.yaml").read_text(
                    encoding="utf-8", errors="replace"
                ),
                args.current_version,
            )
            version, digest, size = build_signed_material(args, www_root)
            http_server = start_local_http_server(www_root, args.http_port)
            manifest_endpoint = manifest_url(args.host, args.http_port)
            payload_endpoint = payload_url(args.host, args.http_port)
            print(
                f"[info] signed lab manifest served on host :{args.http_port} "
                f"(guest fetches {manifest_endpoint})"
            )
        target_descriptor = run_root / "target.vmdk"
        create_vmdk(args.vdiskmanager, target_descriptor, args.target_size)
        if not target_descriptor.is_file():
            raise RuntimeError(
                f"VMware target descriptor was not created: {target_descriptor}"
            )

        vmx_text = render_update_ab_vmx(
            display_name=f"CapyOS signed A/B {run_id}",
            iso_path=args.iso,
            target_descriptor=target_descriptor,
            pipe_name=pipe_name,
            boot_from="cdrom",
        )
        write_vmx(vmx_path, vmx_text)
        installer = start_console(
            args.vmrun, vmx_path, pipe_name, logs["installer"], verbose=False
        )
        try:
            complete_iso_install(
                installer,
                args.step_timeout,
                "us",
                args.user,
                args.password,
                expected_eligible_targets=1,
                target_selection=1,
            )
            recovery_key = extract_recovery_key(installer.text())
            installer.secrets = (recovery_key,)
        finally:
            installer.stop()

        vmx_text = render_update_ab_vmx(
            display_name=f"CapyOS signed A/B {run_id}",
            iso_path=args.iso,
            target_descriptor=target_descriptor,
            pipe_name=pipe_name,
            boot_from="hdd",
        )
        write_vmx(vmx_path, vmx_text)

        boots = 1
        armed = False
        baseline_slot = 1 if bridge_material else 0
        candidate_slot = 1 - baseline_slot
        baseline_version = bridge_material["version"] if bridge_material else args.current_version
        first_version = bridge_material["version"] if bridge_material else version
        first_manifest = bridge_material["manifest_url"] if bridge_material else manifest_endpoint
        first_payload = bridge_material["payload_url"] if bridge_material else payload_endpoint
        first_digest = bridge_material["payload_sha256"] if bridge_material else digest
        for phase, interactive in (("boot1", True), ("boot1b", False)):
            console = start_console(
                args.vmrun, vmx_path, pipe_name, logs[phase],
                secrets=(recovery_key,), verbose=args.verbose,
            )
            try:
                outcome = maybe_run_first_boot_setup(
                    console,
                    args.step_timeout,
                    args.user,
                    args.password,
                    "us",
                    volume_key=recovery_key,
                    module_profile="basic",
                    require_interactive=interactive,
                )
                if outcome == "rebooted":
                    if not interactive:
                        raise RuntimeError(
                            "VMware first boot rebooted twice before the update cycle"
                        )
                    boots += 1
                    continue
                login_shell(args, console)
                if args.production:
                    assert_production_runtime(
                        console, args.step_timeout, args.current_version
                    )
                require_boot_attempt(console.text(), 0, "confirmed")
                assert_guest_uses_vmx_mac(console, args.step_timeout, vmx_path)
                if args.production:
                    configure_production_vmware_network(
                        console, args.step_timeout, production_network
                    )
                assert_provider_ready(console, args.step_timeout)
                if bridge_material and args.offline_recovery_wsl:
                    run_cmd(console, "do-sync", args.step_timeout, expect_optional=True)
                    if not trigger_poweroff(console, args.step_timeout * 2):
                        raise RuntimeError("predecessor did not power off for offline recovery")
                    armed = True
                elif bridge_material:
                    configure_bridge_route(console, args.step_timeout)
                if not args.offline_recovery_wsl:
                    run_cmd(
                        console,
                        "update-channel show",
                        args.step_timeout,
                        expect=first_manifest,
                        expect_ignore_line_breaks=True,
                    )
                if args.production and not args.offline_recovery_wsl:
                    verify_production_public_route(
                        console, args.step_timeout, first_manifest
                    )
                elif not args.offline_recovery_wsl:
                    assert_http_endpoint_reachable(
                        console, args.step_timeout, manifest_endpoint
                    )
                if not args.offline_recovery_wsl:
                    stage_and_arm_update(
                        console,
                        args.step_timeout,
                        expect_version=first_version,
                        expect_payload_url=first_payload,
                        expect_payload_sha256=first_digest,
                    )
                    assert_armed_attempt_state(console, args.step_timeout)
                    sync_and_reboot(args, console)
                armed = True
            finally:
                console.stop()
            if armed:
                break
        if not armed:
            raise RuntimeError("VMware first boot never armed the first attempt")

        if args.offline_recovery_wsl:
            target_descriptor, offline_original, offline_evidence = recover_vmware_copy(
                args, vmx_path, target_descriptor, REPO_ROOT)
            write_vmx(vmx_path, render_update_ab_vmx(
                display_name=f"CapyOS signed offline A/B {run_id}", iso_path=args.iso,
                target_descriptor=target_descriptor, pipe_name=pipe_name, boot_from="hdd"))
            print("[ok] offline production-signed copy staged; original and protected regions unchanged")

        if args.production:
            if bridge_material:
                console = start_console(
                    args.vmrun, vmx_path, pipe_name, logs["bridge"],
                    secrets=(recovery_key,), verbose=args.verbose,
                )
                try:
                    login_shell(args, console)
                    assert_production_runtime(console, args.step_timeout, baseline_version)
                    assert_production_vmware_network_persisted(console, args.step_timeout, production_network)
                    require_boot_attempt(console.text(), baseline_slot, "pending")
                    assert_attempt_pending(console, args.step_timeout)
                    confirm_boot_health(console, args.step_timeout)
                    assert_slot_state(console, args.step_timeout, "health=confirmed [ACTIVE]")
                    run_cmd(console, "update-channel show", args.step_timeout,
                            expect=manifest_endpoint, expect_ignore_line_breaks=True)
                    run_cmd(console, "print-file /system/update/repository.ini", args.step_timeout,
                            expect=f"remote_manifest={manifest_endpoint}", expect_ignore_line_breaks=True)
                    verify_production_public_route(console, args.step_timeout, manifest_endpoint)
                    stage_and_arm_update(console, args.step_timeout, expect_version=version,
                                         expect_payload_url=payload_endpoint, expect_payload_sha256=digest)
                    assert_armed_attempt_state(console, args.step_timeout)
                    sync_and_reboot(args, console)
                finally:
                    console.stop()
            # A confirmed candidate reports the same version as Latest and must
            # not be reapplied. Exercise rollback first, then restage from the
            # restored predecessor and confirm the second attempt.
            console = start_console(
                args.vmrun, vmx_path, pipe_name, logs["boot2"],
                secrets=(recovery_key,), verbose=args.verbose,
            )
            try:
                login_shell(args, console)
                assert_production_vmware_network_persisted(
                    console, args.step_timeout, production_network
                )
                assert_production_runtime(console, args.step_timeout, version)
                require_boot_attempt(console.text(), candidate_slot, "pending")
                assert_attempt_pending(console, args.step_timeout)
                sync_and_reboot(args, console)
            finally:
                console.stop()

            console = start_console(
                args.vmrun, vmx_path, pipe_name, logs["boot3"],
                secrets=(recovery_key,), verbose=args.verbose,
            )
            try:
                login_shell(args, console)
                assert_production_vmware_network_persisted(
                    console, args.step_timeout, production_network
                )
                assert_production_runtime(
                    console, args.step_timeout, baseline_version
                )
                require_boot_attempt(console.text(), baseline_slot, "rollback")
                assert_rollback_reported(console, args.step_timeout)
                assert_slot_state(console, args.step_timeout, "state=failed")
                reapply_cached_update_after_rollback(
                    console,
                    args.step_timeout,
                    expect_version=version,
                    expect_payload_url=payload_endpoint,
                    expect_payload_sha256=digest,
                )
                assert_armed_attempt_state(console, args.step_timeout)
                sync_and_reboot(args, console)
            finally:
                console.stop()

            console = start_console(
                args.vmrun, vmx_path, pipe_name, logs["boot4"],
                secrets=(recovery_key,), verbose=args.verbose,
            )
            try:
                login_shell(args, console)
                assert_production_runtime(console, args.step_timeout, version)
                require_boot_attempt(console.text(), candidate_slot, "pending")
                assert_attempt_pending(console, args.step_timeout)
                confirm_boot_health(console, args.step_timeout)
                assert_slot_state(
                    console, args.step_timeout, "health=confirmed [ACTIVE]"
                )
                verify_production_public_route(
                    console, args.step_timeout, manifest_endpoint
                )
                assert_equal_release_refused(
                    console, args.step_timeout, current_version=version
                )
                trigger_poweroff(console, args.step_timeout * 2)
            finally:
                console.stop()
        else:
            console = start_console(
                args.vmrun, vmx_path, pipe_name, logs["boot2"],
                secrets=(recovery_key,), verbose=args.verbose,
            )
            try:
                login_shell(args, console)
                require_boot_attempt(console.text(), 1, "pending")
                assert_attempt_pending(console, args.step_timeout)
                confirm_boot_health(console, args.step_timeout)
                assert_slot_state(
                    console, args.step_timeout, "health=confirmed [ACTIVE]"
                )
                try:
                    restage_and_arm_update(
                        console, args.step_timeout, expect_version=version
                    )
                except Exception as exc:
                    collect_restage_failure_diagnostics(
                        console, args.step_timeout, payload_endpoint
                    )
                    raise RuntimeError(
                        "second-cycle payload restage failed; diagnostics captured"
                    ) from exc
                assert_armed_attempt_state(console, args.step_timeout)
                sync_and_reboot(args, console)
            finally:
                console.stop()

            console = start_console(
                args.vmrun, vmx_path, pipe_name, logs["boot3"],
                secrets=(recovery_key,), verbose=args.verbose,
            )
            try:
                login_shell(args, console)
                require_boot_attempt(console.text(), 0, "pending")
                assert_attempt_pending(console, args.step_timeout)
                sync_and_reboot(args, console)
            finally:
                console.stop()

            console = start_console(
                args.vmrun, vmx_path, pipe_name, logs["boot4"],
                secrets=(recovery_key,), verbose=args.verbose,
            )
            try:
                login_shell(args, console)
                require_boot_attempt(console.text(), 1, "rollback")
                assert_rollback_reported(console, args.step_timeout)
                assert_slot_state(console, args.step_timeout, "state=failed")
                trigger_poweroff(console, args.step_timeout * 2)
            finally:
                console.stop()

        if args.production:
            evidence = {
                "format": (PRODUCTION_OFFLINE_EVIDENCE_FORMAT if offline_evidence else
                           PRODUCTION_MIGRATION_EVIDENCE_FORMAT if bridge_material else PRODUCTION_EVIDENCE_FORMAT),
                "release_tag": release_tag,
                "track": TRACK,
                "provider": "vmware-workstation",
                "trust_anchor": PRODUCTION_TRUST_ANCHOR,
                "trust_public_key": material["trust_public_key"],
                "predecessor_version": args.current_version,
                "manifest_version": version,
                "manifest_url": manifest_endpoint,
                "payload_url": payload_endpoint,
                "payload_size": str(size),
                "payload_sha256": digest,
                "boot_media_sha256": boot_media_sha256,
                "first_attempt_slot": str(candidate_slot),
                "second_attempt_slot": str(candidate_slot),
                "boots_observed": str(boots + 3 + (1 if bridge_material else 0)),
                "cycle_order": PRODUCTION_CYCLE_ORDER,
                "second_cycle_source": "verified-cache",
                "bootstrap_vmnet": args.vmnet,
                "bootstrap_network_mode": "static",
                "bootstrap_ipv4": production_network["address"],
                "bootstrap_mask": production_network["mask"],
                "bootstrap_gateway": production_network["gateway"],
                "bootstrap_dns": production_network["dns"],
                "lab_override_absent": "yes",
                "public_latest_route": "yes",
                "bootstrap_network_persisted": "yes",
                "second_cycle_cache_reverified": "yes",
                "provider_ready": "yes",
                "signed_manifest_accepted": "yes",
                "payload_verified": "yes",
                "inactive_slot_written": "yes",
                "attempt_armed": "yes",
                "loader_consumed_attempt": "yes",
                "unconfirmed_attempt_spent": "yes",
                "loader_applied_rollback": "yes",
                "rollback_reported": "yes",
                "confirmed_slot_restored": "yes",
                "second_attempt_armed": "yes",
                "health_confirmed": "yes",
                "equal_release_refused": "yes",
                "recovery_key_included": "no",
            }
            if bridge_material:
                evidence.update({
                    "bridge_version": baseline_version,
                    "bridge_manifest_url": first_manifest,
                    "bridge_payload_url": first_payload,
                    "bridge_payload_size": bridge_material["payload_size"],
                    "bridge_payload_sha256": first_digest,
                    "bridge_attempt_slot": str(baseline_slot),
                    "bridge_health_confirmed": "yes",
                    "bridge_route_retired": "yes",
                })
            if offline_evidence:
                del evidence["bridge_route_retired"]
                evidence["bridge_manifest_url"] = first_payload.removesuffix("capyos-bridge64.bin") + "bridge.ini"
                if sha256_file(offline_original) != offline_evidence["source_sha256"]:
                    raise RuntimeError("original image changed after offline recovery")
                evidence.update({
                    "offline_source_sha256": offline_evidence["source_sha256"],
                    "offline_data_sha256": offline_evidence["data_sha256"],
                    "offline_signature_verified": "yes" if offline_evidence["production_bundle_verified"] else "no",
                    "offline_original_unchanged": "yes" if offline_evidence["original_image_unchanged"] else "no",
                    "offline_protected_regions_unchanged": "yes" if offline_evidence["all_bytes_outside_inactive_boot_and_control_unchanged"] else "no",
                })
            validate_production_evidence(evidence)
            rendered_evidence = render_production_evidence(evidence)
        else:
            evidence = {
                "format": EVIDENCE_FORMAT,
                "release_tag": release_tag,
                "track": TRACK,
                "provider": "vmware-workstation",
                "trust_anchor": TRUST_ANCHOR,
                "lab_public_key": args.expected_public_key_hex.lower(),
                "manifest_version": version,
                "manifest_url": manifest_endpoint,
                "payload_url": payload_endpoint,
                "payload_size": str(size),
                "payload_sha256": digest,
                "first_attempt_slot": "1",
                "second_attempt_slot": "0",
                "boots_observed": str(boots + 3),
                "provider_ready": "yes",
                "signed_manifest_accepted": "yes",
                "payload_verified": "yes",
                "inactive_slot_written": "yes",
                "attempt_armed": "yes",
                "loader_consumed_attempt": "yes",
                "health_confirmed": "yes",
                "second_attempt_armed": "yes",
                "unconfirmed_attempt_spent": "yes",
                "loader_applied_rollback": "yes",
                "rollback_reported": "yes",
                "confirmed_slot_restored": "yes",
                "recovery_key_included": "no",
            }
            validate_evidence(evidence)
            rendered_evidence = render_evidence(evidence)
        evidence_path.parent.mkdir(parents=True, exist_ok=True)
        evidence_path.write_text(
            sanitize_public_text(rendered_evidence, (recovery_key,)),
            encoding="ascii",
        )
        completed = True
        mode = "production" if args.production else "lab"
        print(f"[ok] VMware signed A/B {mode} gate passed: {evidence_path}")
        for path in logs.values():
            if path.exists():
                print(f"[ok] evidence log: {path}")
        return 0
    except Exception as exc:  # noqa: BLE001 - the gate reports, never crashes
        print(
            f"[err] VMware signed A/B update gate failed: "
            f"{type(exc).__name__}: {exc}",
            file=sys.stderr,
        )
        print(f"[info] preserving VMware scratch evidence: {run_root}", file=sys.stderr)
        return 1
    finally:
        recovery_key = ""
        if http_server is not None:
            http_server.shutdown()
            http_server.server_close()
        if completed and not args.keep_vm:
            shutil.rmtree(run_root, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
