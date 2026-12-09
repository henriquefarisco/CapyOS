#ifndef CAPYOS_ACPI_AML_INTERNAL_H
#define CAPYOS_ACPI_AML_INTERNAL_H

#include "drivers/acpi/acpi_aml.h"

#define AML_NAME_SEG_MAX 16u

struct aml_parsed_name {
  uint8_t from_root;
  uint8_t parent_ups;
  uint8_t seg_count;
  char segs[AML_NAME_SEG_MAX][4];
};

int aml_parse_pkg_length(const uint8_t *aml, uint32_t end, uint32_t *pos,
                         uint32_t *out_pkg_end);
int aml_parse_name_string(const uint8_t *aml, uint32_t end, uint32_t *pos,
                          struct aml_parsed_name *out);
int16_t aml_resolve_parsed_name(const struct acpi_aml_ns *ns, int16_t scope,
                                const struct aml_parsed_name *name,
                                int search_parents);
int aml_parse_const_int(const uint8_t *aml, uint32_t end, uint32_t *pos,
                        uint64_t *out);
int aml_skip_object(const uint8_t *aml, uint32_t end, uint32_t *pos);

void aml_zero_bytes(void *dst, size_t n);
void aml_copy_bytes(void *dst, const void *src, size_t n);
int aml_name_eq(const char a[4], const char b[4]);

#endif /* CAPYOS_ACPI_AML_INTERNAL_H */
