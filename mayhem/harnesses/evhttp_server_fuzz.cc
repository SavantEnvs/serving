// Fuzz the REST front end's HTTP layer (tensorflow_serving/util/net_http/server):
// EvHTTPServer + EvHTTPRequest (request parsing, header lookup, gzip body
// auto-uncompress, ReadRequestBytes, reply writing).
//
// One server listens on an ephemeral loopback port for the whole process (its
// event loop runs on its own thread, as in tensorflow_model_server). Each input
// is sent as raw bytes on a fresh TCP connection; the write side is then shut
// down and the response is read until the server closes the connection. State
// kept across inputs: the server object and its registered handler, which hold
// no per-request data, so each input's result depends only on that input.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <utility>

#include "absl/strings/string_view.h"
#include "tensorflow_serving/util/net_http/server/public/httpserver.h"
#include "tensorflow_serving/util/net_http/server/public/httpserver_interface.h"
#include "tensorflow_serving/util/net_http/server/public/server_request_interface.h"

namespace net_http = tensorflow::serving::net_http;

namespace {

class ThreadExecutor final : public net_http::EventExecutor {
 public:
  void Schedule(std::function<void()> fn) override {
    std::thread(std::move(fn)).detach();
  }
};

void Handler(net_http::ServerRequestInterface* req) {
  std::string resp;
  resp.append(req->http_method().data(), req->http_method().size());
  resp.append(" ");
  resp.append(req->uri_path().data(), req->uri_path().size());
  resp.append("\n");
  for (absl::string_view h : req->request_headers()) {
    absl::string_view v = req->GetRequestHeader(h);
    resp.append(h.data(), h.size());
    resp.append(": ");
    resp.append(v.data(), v.size());
    resp.append("\n");
  }
  // Headers the request may well not carry: GetRequestHeader must cope with
  // evhttp_find_header() returning NULL.
  for (const char* name : {"Content-Type", "Content-Encoding", "Accept",
                           "X-Not-There"}) {
    absl::string_view v = req->GetRequestHeader(name);
    resp.append(v.data(), v.size());
  }
  int64_t n = 0;
  auto chunk = req->ReadRequestBytes(&n);
  while (chunk != nullptr) {
    resp.append(chunk.get(), static_cast<size_t>(n));
    chunk = req->ReadRequestBytes(&n);
  }
  req->WriteResponseString(resp);
  net_http::SetContentTypeTEXT(req);
  req->Reply();
}

int g_port = 0;
std::unique_ptr<net_http::HTTPServerInterface> g_server;

}  // namespace

extern "C" int LLVMFuzzerInitialize(int*, char***) {
  auto options = std::make_unique<net_http::ServerOptions>();
  options->AddPort(0);
  options->AddIPAddress("127.0.0.1");
  options->SetExecutor(std::make_unique<ThreadExecutor>());
  g_server = net_http::CreateEvHTTPServer(std::move(options));
  if (g_server == nullptr) abort();
  net_http::RequestHandlerOptions handler_options;
  handler_options.set_auto_uncompress_input(true);
  g_server->RegisterRequestDispatcher(
      [](net_http::ServerRequestInterface*) -> net_http::RequestHandler {
        return Handler;
      },
      handler_options);
  if (!g_server->StartAcceptingRequests()) abort();
  g_port = g_server->listen_port();
  return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) abort();
  sockaddr_in addr = {};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(static_cast<uint16_t>(g_port));
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    abort();
  }
  size_t off = 0;
  while (off < size) {
    ssize_t w = send(fd, data + off, size - off, MSG_NOSIGNAL);
    if (w <= 0) break;  // server closed early (e.g. rejected the request)
    off += static_cast<size_t>(w);
  }
  shutdown(fd, SHUT_WR);
  char buf[4096];
  while (recv(fd, buf, sizeof(buf), 0) > 0) {
  }
  close(fd);
  return 0;
}
