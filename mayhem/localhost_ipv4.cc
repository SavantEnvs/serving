// Test-environment shim, linked into upstream's net_http gtest binaries ONLY (never into a
// fuzz target). Container builds (docker build, `docker run --network none`) have no IPv6, so
// EvHTTPServer's bind to "::" falls back to 0.0.0.0, but upstream's test client connects to
// "localhost", which getaddrinfo may resolve to ::1 first -> every request fails. Resolve
// "localhost" as 127.0.0.1 instead. This mocks the environment (libc resolver), not project code.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dlfcn.h>
#include <netdb.h>
#include <string.h>

extern "C" int getaddrinfo(const char* node, const char* service, const struct addrinfo* hints,
                           struct addrinfo** res) {
  using fn_t = int (*)(const char*, const char*, const struct addrinfo*, struct addrinfo**);
  static fn_t real = reinterpret_cast<fn_t>(dlsym(RTLD_NEXT, "getaddrinfo"));
  if (node != nullptr && strcmp(node, "localhost") == 0) node = "127.0.0.1";
  return real(node, service, hints, res);
}
