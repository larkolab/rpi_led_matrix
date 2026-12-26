// A small web server to show live what the camera sees, shared by
// gesture-test and evil-eyes. It listens on 127.0.0.1 only: reach it through an
// SSH tunnel (ssh -L 8090:127.0.0.1:8090 ...).
//
//   GET /          the page
//   GET /look?id   waits for a look newer than id: {"run","id",...,"jpg"}
//   GET /state     what the program is doing now, as last given to SetState()

#pragma once

#include <netinet/in.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>

class ViewServer {
 public:
  // keep: how many pictures to remember, for Picture().
  ViewServer(const char *page, size_t keep) : page_(page), keep_(keep) {}
  virtual ~ViewServer() {}

  bool Start(int port) {
    signal(SIGPIPE, SIG_IGN);  // browsers hang up
    server_ = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    const int one = 1;
    setsockopt(server_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::bind(server_, (sockaddr *)&a, sizeof(a)) != 0 || listen(server_, 8) != 0) return false;
    std::thread([this] {
      for (;;) {
        const int fd = accept4(server_, nullptr, nullptr, SOCK_CLOEXEC);
        if (fd < 0) { usleep(100000); continue; }
        std::thread([this, fd] { Serve(fd); close(fd); }).detach();
      }
    }).detach();
    return true;
  }

  // Is a page open? If not, there is no point in preparing pictures.
  bool Watched() const { return server_ >= 0 && time(nullptr) - asked_at_ < 5; }

  // fields: JSON members of this look, without braces.
  void AddLook(const cv::Mat &bgr, const std::string &fields) {
    std::vector<uint8_t> jpg;
    cv::imencode(".jpg", bgr, jpg, {cv::IMWRITE_JPEG_QUALITY, 80});
    Look look;
    look.bgr = bgr;
    {
      std::lock_guard<std::mutex> l(mu_);
      look.id = ++last_id_;
      look.json = "{\"run\":" + std::to_string(run_) + ",\"id\":" + std::to_string(look.id) +
                  "," + fields + ",\"jpg\":\"" + Base64(jpg) + "\"}";
      looks_.push_back(std::move(look));
      if (looks_.size() > keep_) looks_.pop_front();
    }
    cv_.notify_all();
  }

  void SetState(const std::string &json) {
    std::lock_guard<std::mutex> l(mu_);
    state_ = json;
  }

  static std::string Base64(const std::vector<uint8_t> &d) {
    static const char *abc = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string o;
    for (size_t i = 0; i < d.size(); i += 3) {
      const uint32_t v = d[i] << 16 | (i + 1 < d.size() ? d[i + 1] << 8 : 0) |
                         (i + 2 < d.size() ? d[i + 2] : 0);
      o += abc[v >> 18];
      o += abc[v >> 12 & 63];
      o += i + 1 < d.size() ? abc[v >> 6 & 63] : '=';
      o += i + 2 < d.size() ? abc[v & 63] : '=';
    }
    return o;
  }

 protected:
  // Answers requests of the page beyond the common ones; false = unknown.
  virtual bool Handle(int, const std::string &) { return false; }

  cv::Mat Picture(long id) {
    std::lock_guard<std::mutex> l(mu_);
    for (const Look &k : looks_)
      if (k.id == id) return k.bgr;
    return cv::Mat();
  }

  static void Reply(int fd, const char *status, const char *type, const std::string &body) {
    std::string out = std::string("HTTP/1.1 ") + status + "\r\nContent-Type: " + type +
                      "\r\nCache-Control: no-store\r\nConnection: close\r\nContent-Length: " +
                      std::to_string(body.size()) + "\r\n\r\n" + body;
    for (size_t n = 0; n < out.size();) {
      const ssize_t k = write(fd, out.data() + n, out.size() - n);
      if (k <= 0) return;
      n += k;
    }
  }

 private:
  struct Look { long id = 0; cv::Mat bgr; std::string json; };

  void Serve(int fd) {
    timeval tv = {5, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    std::string q;
    char b[2048];
    while (q.find("\r\n\r\n") == std::string::npos && q.size() < 16384) {
      const ssize_t k = read(fd, b, sizeof(b));
      if (k <= 0) return;
      q.append(b, k);
    }
    asked_at_ = time(nullptr);
    // Other web sites must not reach this page through a name of their own.
    if (q.find("\r\nHost: localhost:") == std::string::npos &&
        q.find("\r\nHost: 127.0.0.1:") == std::string::npos)
      return Reply(fd, "403 Forbidden", "text/plain", "open it as localhost");
    if (q.rfind("GET / ", 0) == 0)
      return Reply(fd, "200 OK", "text/html; charset=utf-8", page_);
    if (q.rfind("GET /look?", 0) == 0) {
      const long seen = atol(q.c_str() + 10);
      std::unique_lock<std::mutex> l(mu_);
      cv_.wait_for(l, std::chrono::seconds(3), [&] { return last_id_ != seen && last_id_ > 0; });
      const std::string json = last_id_ != seen && last_id_ > 0 ? looks_.back().json : "{}";
      l.unlock();
      return Reply(fd, "200 OK", "application/json", json);
    }
    if (q.rfind("GET /state", 0) == 0) {
      std::unique_lock<std::mutex> l(mu_);
      const std::string json = state_;
      l.unlock();
      return Reply(fd, "200 OK", "application/json", json);
    }
    if (!Handle(fd, q)) Reply(fd, "404 Not Found", "text/plain", "not found");
  }

  const char *page_;
  const size_t keep_;
  int server_ = -1;  // set once by Start()
  std::atomic<time_t> asked_at_{0};
  std::mutex mu_;
  std::condition_variable cv_;
  std::deque<Look> looks_;
  std::string state_ = "{}";
  long last_id_ = 0;
  const long run_ = time(nullptr);  // tells open pages that the program restarted
};
