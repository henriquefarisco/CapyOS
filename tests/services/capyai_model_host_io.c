#include <capylibc/capylibc.h>
#include <unistd.h>

long capy_read(int fd, void *buffer, size_t bytes) { return read(fd, buffer, bytes); }
long capy_write(int fd, const void *buffer, size_t bytes) { return write(fd, buffer, bytes); }
