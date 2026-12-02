# CapyOS 0.12.0+20261202

Version `0.12.0+20261202` brings the complete FunctionGemma 270M model to
CapyIA. The native encoder runs in a restricted user-mode process. CapyIA uses
the Portuguese intent selector for requests such as creating a note with
multiple lines and appending to the last file used during the session. File
operations continue to use the existing CapyOS permissions.

## Installation and update

CapyOS downloads the 584 MB model package in the background after initial setup
or after the new A/B slot is confirmed. Each part is authenticated against the
catalog compiled into the kernel. The encrypted data volume retains the model
for offline use. Initial download time depends on networking and storage
performance. The standard installer and signed OTA deliver the runtime.

The model files are governed by the Gemma Terms of Use and the use restrictions
in Section 3.2. The model release provides the agreement and notices.
[FunctionGemma model files](https://github.com/henriquefarisco/CapyOS/releases/tag/functiongemma-v1)

## Compatibility and validation

- CapyAI 0.3.0 supplies the encoder and catalog. The signed module index
  continues using the compatible 0.2.2 core artifact.
- The model store uses private bulk files on CapyFS. Existing regular files
  keep their layout and bounds. The standard OTA payload remains below 8 MiB.
- Local QEMU testing covered installation, full model delivery after a signed
  A/B update, preservation of the earlier installation's data and offline
  inference across a reboot. VMware also passed offline inference and the
  follow-up note edit.
