// Fuzz tensorflow_serving/util/net_http/compression (ZLib / GZipHeader): the gzip
// decoder the REST server runs on every "Content-Encoding: gzip" request body.
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "tensorflow_serving/util/net_http/compression/gzip_zlib.h"

using tensorflow::serving::net_http::GZipHeader;
using tensorflow::serving::net_http::ZLib;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  const Bytef* src = reinterpret_cast<const Bytef*>(data);

  // 1) The exact call EvHTTPRequest::UncompressGzipBody makes, with the
  //    server's default limit (kMaxUncompressedBytes).
  {
    ZLib zlib;
    Bytef* out = nullptr;
    uLongf out_len = ZLib::kMaxUncompressedBytes;
    int err = zlib.UncompressGzipAndAllocate(&out, &out_len, src, size);
    if (err == Z_OK && out != nullptr) {
      std::allocator<Bytef>().deallocate(out, out_len);
    }
  }

  // 2) Streaming decode in small chunks plus the footer check.
  {
    ZLib zlib;
    std::vector<Bytef> buf(4096);
    const Bytef* p = src;
    uLong remaining = size;
    for (int rounds = 0; remaining > 0 && rounds < 64; ++rounds) {
      uLong chunk = remaining < 97 ? remaining : 97;
      uLong left = chunk;
      uLongf out_len = buf.size();
      int err = zlib.UncompressAtMost(buf.data(), &out_len, p, &left);
      p += chunk - left;
      remaining -= chunk - left;
      if (err != Z_OK && err != Z_BUF_ERROR) break;
      if (left == chunk && out_len == 0) break;  // no progress
    }
    (void)zlib.UncompressChunkDone();
    (void)zlib.IsGzipFooterValid();
  }

  // 3) The gzip header state machine on its own.
  {
    GZipHeader gzh;
    const char* end = nullptr;
    (void)gzh.ReadMore(reinterpret_cast<const char*>(data),
                       static_cast<int>(size), &end);
    (void)ZLib::HasGzipHeader(reinterpret_cast<const char*>(data),
                              static_cast<int>(size));
  }
  return 0;
}
