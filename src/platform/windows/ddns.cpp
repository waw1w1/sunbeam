/**
 * @file src/platform/windows/ddns.cpp
 * @brief Manage an unmodified ddns-go worker without exposing its web server.
 */
#include "ddns.h"

#include "utf_utils.h"

// MinGW exposes adapter address types only if Winsock precedes iphlpapi.h.
#include <winsock2.h>
#include <ws2tcpip.h>

// Standard and remaining Windows headers.
#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iphlpapi.h>
#include <mutex>
#include <sddl.h>
#include <thread>
#include <utility>
#include <wincrypt.h>
#include <windns.h>

namespace ddns {
  using json = nlohmann::json;
  namespace fs = std::filesystem;
  using namespace std::chrono_literals;

  namespace {
    /// @brief Upstream identifier, display name, account field and secret field.
    const json providers = {
      {"alidns", {"Aliyun DNS", "AccessKey ID", "AccessKey Secret"}},
      {"aliesa", {"Aliyun ESA", "AccessKey ID", "AccessKey Secret"}},
      {"tencentcloud", {"Tencent Cloud", "SecretId", "SecretKey"}},
      {"dnspod", {"DNSPod", "ID", "Token"}},
      {"cloudflare", {"Cloudflare", "", "Token"}},
      {"huaweicloud", {"Huawei Cloud", "Access Key ID", "Secret Access Key"}},
      {"baiducloud", {"Baidu Cloud", "AccessKey ID", "AccessKey Secret"}},
      {"porkbun", {"Porkbun", "API Key", "Secret Key"}},
      {"godaddy", {"GoDaddy", "", "Personal Access Token"}},
      {"namecheap", {"Namecheap", "", "Password"}},
      {"namesilo", {"NameSilo", "", "Password"}},
      {"vercel", {"Vercel", "", "Token"}},
      {"dynadot", {"Dynadot", "", "Password"}},
      {"trafficroute", {"TrafficRoute", "AccessKey", "SecretAccessKey"}},
      {"dynv6", {"dynv6", "", "Token"}},
      {"spaceship", {"Spaceship", "API Key", "API Secret"}},
      {"dnsla", {"DNS.LA", "API ID", "API Key"}},
      {"nowcn", {"Now.cn", "AccessInstanceID", "AccessKeySecret"}},
      {"eranet", {"Eranet", "AccessInstanceID", "AccessKeySecret"}},
      {"tnethk", {"Tnet.hk", "AccessInstanceID", "AccessKeySecret"}},
      {"gcore", {"Gcore", "", "API Token"}},
      {"edgeone", {"EdgeOne", "SecretId", "SecretKey"}},
      {"nsone", {"NS1", "", "API Key"}},
      {"name_com", {"Name.com", "Username", "Token"}},
      {"rainyun", {"RainYun", "Domain ID", "API Key"}},
      {"cloudns", {"ClouDNS", "Auth ID", "Auth Password"}},
      {"desec", {"deSEC", "", "Token"}}
    };

    /// @brief Trusted public address sources, grouped by address family.
    const json sources = {
      {"ipv4", {"https://4.ipw.cn", "https://ip.3322.net", "https://ddns.oray.com/checkip", "https://api.ipify.org"}},
      {"ipv6", {"https://6.ipw.cn", "https://v6.ident.me", "https://speed.neu6.edu.cn/getIP.php"}}
    };

    /** @brief Reject malformed inputs without including any submitted values in errors. */
    void require(bool ok) {
      if (!ok) {
        throw std::invalid_argument("DDNS");
      }
    }

    /** @brief Read a bounded integer without narrowing untrusted values first. */
    int number(const json &value, int low, int high) {
      require(value.is_number_integer() && value >= low && value <= high);
      return value.get<int>();
    }

    /** @brief Restrict records to ordinary hostnames, punycode and wildcard labels. */
    bool valid_host(const std::string &host) {
      if (host.empty() || host.size() > 253 || host.back() == '.' || host.find('.') == std::string::npos) {
        return false;
      }
      for (size_t pos = 0; pos < host.size();) {
        const auto end = host.find('.', pos);
        const auto label = host.substr(pos, end - pos);
        if (!(pos == 0 && label == "*") && (label.empty() || label.size() > 63 || label.front() == '-' || label.back() == '-' || label.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") != std::string::npos)) {
          return false;
        }
        if (end == std::string::npos) {
          break;
        }
        pos = end + 1;
      }
      return true;
    }
  }  // namespace

  json normalize(const json &input, const json &previous) {
    const auto &groups = input.at("dnsconf");
    const bool enabled = input.at("enabled").get<bool>();
    require(groups.is_array() && groups.size() <= 16 && (!enabled || !groups.empty()));
    const auto resolver = input.value("resolver", "");
    IN6_ADDR addr {};
    require(resolver.empty() || (resolver.find('\0') == std::string::npos && (InetPtonA(AF_INET, resolver.c_str(), &addr) == 1 || InetPtonA(AF_INET6, resolver.c_str(), &addr) == 1)));
    json result = {{"enabled", enabled}, {"interval", number(input.at("interval"), 30, 86400)}, {"cache", number(input.at("cache"), 0, 1000)}, {"resolver", resolver}, {"dnsconf", json::array()}};
    bool adapters_only = !groups.empty();
    for (const auto &group : groups) {
      const auto &dns = group.at("dns");
      const auto provider = dns.at("name").get<std::string>();
      require(providers.contains(provider));
      auto id = dns.value("id", "");
      auto secret = dns.value("secret", "");
      if (group.contains("slot") && (secret.empty() || id.empty())) {
        const int slot = number(group.at("slot"), 0, 15);
        const auto &old = previous.at("dnsconf").at(slot).at("dns");
        if (old.at("name") == provider) {
          if (id.empty()) {
            id = old.at("id");
          }
          if (secret.empty()) {
            secret = old.at("secret");
          }
        }
      }
      require(!secret.empty() && (providers.at(provider).at(1) == "" || !id.empty()));
      json clean = {{"name", group.value("name", "")}, {"httpinterface", group.value("httpinterface", "")}, {"ttl", std::to_string(number(group.at("ttl"), 1, 86400))}, {"dns", {{"name", provider}, {"id", id}, {"secret", secret}, {"extparam", dns.value("extparam", "")}}}};
      bool active = false;
      for (const auto key : {"ipv4", "ipv6"}) {
        const auto &ip = group.at(key);
        const auto type = ip.at("gettype").get<std::string>();
        const auto iface = ip.value("netinterface", "");
        const auto url = ip.value("url", "");
        const auto &allowed = sources.at(key);
        const bool on = ip.at("enable").get<bool>();
        require(type == "url" || type == "netInterface");
        require(url.empty() || std::find(allowed.begin(), allowed.end(), url) != allowed.end());
        require(!on || !(type == "url" ? url : iface).empty());
        const auto &domains = ip.at("domains");
        require(domains.is_array() && domains.size() <= 32 && (!on || !domains.empty()));
        for (const auto &domain : domains) {
          require(valid_host(domain.get<std::string>()));
        }
        clean[key] = {{"enable", on}, {"gettype", type}, {"url", url}, {"netinterface", iface}, {"domains", domains}, {"ipv6reg", ip.value("ipv6reg", "")}};
        adapters_only &= !on || type == "netInterface";
        active |= on;
      }
      require(active);
      result["dnsconf"].push_back(std::move(clean));
    }
    // Migrate existing adapter-only installations without changing URL polling.
    result["on_change"] = adapters_only && input.value("on_change", true);
    return result;
  }

  json redact(json settings) {
    size_t slot = 0;
    for (auto &item : settings.at("dnsconf")) {
      item["slot"] = slot++;
      item["ttl"] = std::stoi(item.at("ttl").get<std::string>());
      item["dns"]["id"] = "";
      item["dns"]["secret"] = "";
    }
    return settings;
  }

  namespace {
    /** @brief Locate tools relative to the host executable, never through PATH. */
    fs::path root() {
      wchar_t path[32768];
      const auto length = GetModuleFileNameW(nullptr, path, std::size(path));
      require(length && length < std::size(path));
      return fs::path(path).parent_path();
    }

    /** @brief Protect persistent settings with the host account's DPAPI key. */
    std::string crypt(std::string data, bool encrypt) {
      DATA_BLOB in {static_cast<DWORD>(data.size()), reinterpret_cast<BYTE *>(data.data())}, out {};
      require(encrypt ? CryptProtectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out) : CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out));
      std::string result(reinterpret_cast<char *>(out.pbData), out.cbData);
      SecureZeroMemory(out.pbData, out.cbData);
      LocalFree(out.pbData);
      return result;
    }

    /** @brief Create a fresh protected file before writing the first byte. */
    void write_private(const fs::path &file, const std::string &content) {
      PSECURITY_DESCRIPTOR descriptor = nullptr;
      require(ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;FA;;;SY)(A;;FA;;;OW)", SDDL_REVISION_1, &descriptor, nullptr));
      SECURITY_ATTRIBUTES sa {sizeof(sa), descriptor, FALSE};
      HANDLE handle = CreateFileW(file.c_str(), GENERIC_WRITE, 0, &sa, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
      LocalFree(descriptor);
      require(handle != INVALID_HANDLE_VALUE);
      DWORD written = 0;
      const bool ok = WriteFile(handle, content.data(), static_cast<DWORD>(content.size()), &written, nullptr) && written == content.size();
      CloseHandle(handle);
      if (!ok) {
        DeleteFileW(file.c_str());
      }
      require(ok);
    }

    /** @brief List the friendly names used by Go net.Interfaces on Windows. */
    json adapters(const json *watch = nullptr) {
      ULONG size = 16384;
      std::vector<BYTE> buffer(size);
      for (int i = 0; i < 3; ++i) {
        auto *head = reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buffer.data());
        const auto status = GetAdaptersAddresses(AF_UNSPEC, 0, nullptr, head, &size);
        if (status == ERROR_BUFFER_OVERFLOW) {
          buffer.resize(size);
          continue;
        }
        json names = watch ? json::object() : json::array();
        if (watch) {
          require(status == NO_ERROR || status == ERROR_NO_DATA);
        }
        if (status == NO_ERROR) {
          for (auto *it = head; it; it = it->Next) {
            if (it->OperStatus == IfOperStatusUp && it->IfType != IF_TYPE_SOFTWARE_LOOPBACK && it->FriendlyName) {
              auto name = utf_utils::to_utf8(it->FriendlyName);
              if (!watch) {
                names.push_back(name);
                continue;
              }
              for (auto *unicast = it->FirstUnicastAddress; unicast; unicast = unicast->Next) {
                auto *addr = unicast->Address.lpSockaddr;
                if (!addr || unicast->DadState != IpDadStatePreferred) {
                  continue;
                }
                const bool v6 = addr->sa_family == AF_INET6;
                if (!v6 && addr->sa_family != AF_INET) {
                  continue;
                }
                const auto &groups = watch->at("dnsconf");
                if (std::none_of(groups.begin(), groups.end(), [&](const json &group) {
                      const auto &source = group.at(v6 ? "ipv6" : "ipv4");
                      return source.at("enable").get<bool>() && source.at("netinterface") == name;
                    })) {
                  continue;
                }
                auto *bytes = v6 ? static_cast<void *>(&reinterpret_cast<sockaddr_in6 *>(addr)->sin6_addr) :
                                   static_cast<void *>(&reinterpret_cast<sockaddr_in *>(addr)->sin_addr);
                if (v6 && (*static_cast<BYTE *>(bytes) & 0xe0) != 0x20) {
                  continue;
                }
                char ip[INET6_ADDRSTRLEN] {};
                if (InetNtopA(addr->sa_family, bytes, ip, sizeof(ip))) {
                  names[name][ip] = true;
                }
              }
            }
          }
        }
        return names;
      }
      return json::array();
    }

    /** @brief Resolve configured A and AAAA records, separately from worker health. */
    json answers(const json &groups, std::stop_token token) {
      json records = json::array();
      for (const auto &group : groups) {
        for (const auto key : {"ipv4", "ipv6"}) {
          if (!group.at(key).at("enable").get<bool>()) {
            continue;
          }
          const WORD type = std::string_view(key) == "ipv4" ? DNS_TYPE_A : DNS_TYPE_AAAA;
          for (const auto &domain : group.at(key).at("domains")) {
            if (token.stop_requested()) {
              return json::array();
            }
            auto host = domain.get<std::string>();
            if (host.starts_with("*.")) {
              continue;
            }
            PDNS_RECORDA list = nullptr;
            json values = json::array();
            if (DnsQuery_A((host + ".").c_str(), type, DNS_QUERY_NO_NETBT | DNS_QUERY_NO_HOSTS_FILE, nullptr, &list, nullptr) == 0) {
              for (auto *it = list; it; it = it->pNext) {
                if (it->wType != type) {
                  continue;
                }
                char text[INET6_ADDRSTRLEN] {};
                if (InetNtopA(type == DNS_TYPE_A ? AF_INET : AF_INET6, &it->Data, text, sizeof(text))) {
                  values.push_back(text);
                }
              }
              DnsRecordListFree(list, DnsFreeRecordList);
            }
            records.push_back({{"host", host}, {"family", key}, {"values", values}});
          }
        }
      }
      return records;
    }

    /** @brief Serialize worker changes and reap the entire job on host exit. */
    struct manager {
      std::mutex lock;  ///< Guards settings and process state.
      const fs::path directory = root() / "config";  ///< Host configuration directory.
      const fs::path saved = directory / "ddns.dat";  ///< DPAPI ciphertext.
      const fs::path runtime = directory / "ddns-runtime.yaml";  ///< Restricted worker input.
      const fs::path exe = root() / "tools" / "ddns-go.exe";  ///< Bundled executable.
      const fs::path once_exe = root() / "tools" / "ddns-once.exe";  ///< One-shot provider adapter.
      json settings = {{"on_change", false}, {"enabled", false}, {"interval", 300}, {"cache", 5}, {"resolver", ""}, {"dnsconf", json::array()}};  ///< Private state.
      json events = json::array();  ///< Bounded, credential-free event history.
      HANDLE output = nullptr;  ///< Read end of the private worker pipe.
      std::string pending;  ///< Partial log line, never returned to the client.
      HANDLE process = nullptr;  ///< Only the worker we created.
      HANDLE job = nullptr;  ///< Kill-on-close job.
      unsigned retries = 0;  ///< Consecutive failed starts.
      std::chrono::steady_clock::time_point launched {};  ///< Last start time.
      std::condition_variable_any wake;  ///< No polling while disabled.
      bool cleanup_pending = false;  ///< Remove the restricted input after startup.
      using clock = std::chrono::steady_clock;
      HANDLE notification = nullptr;  ///< Windows address-change subscription.
      json addresses;  ///< Last adapter snapshot, never persisted.
      clock::time_point changed = clock::time_point::max();  ///< Debounced OS notification.
      clock::time_point retry = clock::time_point::max();  ///< Next failed check retry.
      std::string outcome;  ///< Last completed event-mode result.
      bool reschedule = false;  ///< Recalculate wait after changes.
      std::jthread monitor;  ///< Joined before handle cleanup.
      json records;  ///< Latest user-requested DNS answers.
      bool checking = false;  ///< Limit DNS checks to one background job.
      std::jthread lookup;  ///< Joined before its result storage is destroyed.

      /** @brief Restore only validated settings, never arbitrary YAML. */
      manager() {
        DeleteFileW(runtime.c_str());
        if (fs::exists(saved)) {
          std::ifstream stream(saved, std::ios::binary);
          auto data = json::parse(crypt(std::string(std::istreambuf_iterator<char>(stream), {}), false));
          for (auto &group : data.at("dnsconf")) {
            group["ttl"] = std::stoi(group.at("ttl").get<std::string>());
          }
          settings = normalize(data, {});
        }
      }

      /** @brief Join the supervisor before closing the job. */
      ~manager() {
        if (notification) {
          CancelMibChangeNotify2(notification);
        }
        if (monitor.joinable()) {
          monitor.request_stop();
          monitor.join();
        }
        stop();
      }

      /** @brief Store event codes only, never raw provider output or request bodies. */
      void log(const char *event) {
        if (events.size() >= 50) {
          events.erase(events.begin());
        }
        events.push_back({{"time", std::time(nullptr)}, {"event", event}});
      }

      /** @brief Close only our job and remove the plaintext worker file. */
      void stop() {
        if (output) {
          CloseHandle(std::exchange(output, nullptr));
        }
        pending.clear();
        if (job) {
          CloseHandle(std::exchange(job, nullptr));
        }
        if (process) {
          WaitForSingleObject(process, 3000);
          CloseHandle(std::exchange(process, nullptr));
        }
        DeleteFileW(runtime.c_str());
      }

      /** @brief Classify output without persisting provider responses, IPs or credentials. */
      void read_events() {
        DWORD available = 0;
        std::array<char, 8192> buffer;
        if (!output || !PeekNamedPipe(output, nullptr, 0, nullptr, &available, nullptr) || !available) {
          return;
        }
        DWORD count = 0;
        if (!ReadFile(output, buffer.data(), std::min<DWORD>(available, buffer.size()), &count, nullptr)) {
          return;
        }
        pending.append(buffer.data(), count);
        for (size_t end; (end = pending.find('\n')) != std::string::npos;) {
          const auto line = pending.substr(0, end);
          pending.erase(0, end + 1);
          if (line.contains("失败") || line.contains("异常") || line.contains("未能") || line.contains("错误") || line.contains("failed") || line.contains("error")) {
            log("workerError");
          } else if (line.contains("成功!") && line.contains("解析")) {
            log("recordUpdated");
          } else if (line.contains("未改变") || line.contains("没有变化")) {
            log("unchanged");
          }
        }
        if (pending.size() > buffer.size()) {
          pending.clear();
        }
      }

      /** @brief Inherit only the worker pipes, never the host's sockets or service handles. */
      PROCESS_INFORMATION spawn(const fs::path &program, std::wstring &command, const std::string &input) {
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        std::vector<BYTE> storage(size);
        STARTUPINFOEXW si {};
        si.StartupInfo.cb = sizeof(si);
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        require(InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size));
        SECURITY_ATTRIBUTES sa {sizeof(sa), nullptr, TRUE};
        HANDLE writer = nullptr;
        PROCESS_INFORMATION pi {};
        HANDLE reader = nullptr;
        HANDLE sender = nullptr;
        DWORD written = 0;
        // The complete bounded payload fits in this pipe before the child starts.
        const bool ready = input.empty() || (input.size() <= 262144 &&
                                             CreatePipe(&reader, &sender, &sa, static_cast<DWORD>(input.size())) &&
                                             SetHandleInformation(sender, HANDLE_FLAG_INHERIT, 0) &&
                                             WriteFile(sender, input.data(), static_cast<DWORD>(input.size()), &written, nullptr) && written == input.size());
        if (sender) {
          CloseHandle(sender);
        }
        const bool pipe = ready && CreatePipe(&output, &writer, &sa, 65536) &&
                          SetHandleInformation(output, HANDLE_FLAG_INHERIT, 0);
        HANDLE handles[] {writer, reader};
        si.StartupInfo.hStdInput = reader;
        si.StartupInfo.hStdOutput = si.StartupInfo.hStdError = writer;
        const bool created = pipe && UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles, reader ? sizeof(handles) : sizeof(HANDLE), nullptr, nullptr) &&
                             CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, TRUE, EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, program.parent_path().c_str(), &si.StartupInfo, &pi);
        if (reader) {
          CloseHandle(reader);
        }
        DeleteProcThreadAttributeList(si.lpAttributeList);
        if (writer) {
          CloseHandle(writer);
        }
        require(created);
        return pi;
      }

      /** @brief Start suspended so the child cannot escape job supervision. */
      void launch(const json &config) {
        stop();
        changed = retry = clock::time_point::max();
        reschedule = true;
        wake.notify_all();
        if (!config.at("enabled").get<bool>()) {
          log("disabled");
          return;
        }
        try {
          // JSON is a flow-style YAML subset accepted by upstream yaml.v3.
          json worker = {{"dnsconf", config.at("dnsconf")}, {"notallowwanaccess", true}, {"lang", "zh-cn"}};
          const bool once = config.at("on_change").get<bool>();
          const auto &program = once ? once_exe : exe;
          auto command = L"\"" + program.wstring() + L"\"";
          std::string input;
          const auto resolver = config.at("resolver").get<std::string>();
          if (once) {
            require(notification != nullptr);
            addresses = adapters(&config);
            worker["resolver"] = resolver;
            input = worker.dump();
          } else {
            write_private(runtime, worker.dump());
            cleanup_pending = true;
            command += L" -noweb -c \"" + runtime.wstring() + L"\" -f " +
                       std::to_wstring(config.at("interval").get<int>()) + L" -cacheTimes " + std::to_wstring(config.at("cache").get<int>());
            if (!resolver.empty()) {
              command += L" -dns " + utf_utils::from_utf8(resolver);
            }
          }
          job = CreateJobObjectW(nullptr, nullptr);
          JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits {};
          limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
          require(job && SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)));
          auto pi = spawn(program, command, input);
          process = pi.hProcess;
          const bool ok = AssignProcessToJobObject(job, process) && ResumeThread(pi.hThread) != DWORD(-1);
          CloseHandle(pi.hThread);
          if (!ok) {
            TerminateProcess(process, 1);
          }
          require(ok);
          launched = std::chrono::steady_clock::now();
          log("started");
        } catch (...) {
          stop();
          log("failed");
          throw;
        }
      }

      /** @brief Replace the encrypted settings atomically and roll back a failed launch. */
      void apply(json next) {
        fs::create_directories(directory);
        const auto temp = directory / "ddns.dat.new";
        DeleteFileW(temp.c_str());
        write_private(temp, crypt(next.dump(), true));
        try {
          launch(next);
          require(MoveFileExW(temp.c_str(), saved.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH));
          settings = std::move(next);
          outcome.clear();
          lookup.request_stop();
          records = nullptr;
          wake.notify_all();
          retries = 0;
        } catch (...) {
          DeleteFileW(temp.c_str());
          trigger();
          throw;
        }
      }

      /** @brief Report actual child liveness, independently of DNS propagation. */
      bool running() const {
        return process && WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
      }

      /** @brief Record the signal only. Adapter enumeration runs outside the Windows callback. */
      static void CALLBACK address_changed(void *context, PMIB_UNICASTIPADDRESS_ROW, MIB_NOTIFICATION_TYPE) {
        auto &self = *static_cast<manager *>(context);
        std::lock_guard guard(self.lock);
        if (self.settings.at("enabled") == true && self.settings.at("on_change") == true) {
          self.changed = clock::now() + 1s;
          self.reschedule = true;
          self.wake.notify_all();
        }
      }

      /** @brief Retry failed checks without ever entering an endless fast loop. */
      void failure(const char *reason) {
        outcome = reason;
        log(reason);
        retry = clock::now() + retry_delay(retries);
        if (retries < 3) {
          ++retries;
        }
        log("retryScheduled");
        reschedule = true;
        wake.notify_all();
      }

      /** @brief Start one check, retaining the saved configuration if a launch fails. */
      void trigger() {
        try {
          launch(settings);
        } catch (...) {
          failure("failed");
        }
      }

      /** @brief Process one completion or timeout and preserve notifications received in flight. */
      void finish(bool once, bool timeout) {
        DWORD code = 1;
        if (!timeout) {
          GetExitCodeProcess(process, &code);
        }
        stop();
        if (!once) {
          failure("exited");
          return;
        }
        if (timeout || (code != 0 && code != 10)) {
          failure(timeout ? "timedOut" : code == 11 ? "noAddress" :
                                                      "workerError");
          return;
        }
        retries = 0;
        retry = clock::time_point::max();
        outcome = code == 0 ? "recordUpdated" : "unchanged";
        log(outcome.c_str());
      }

      /** @brief Sleep indefinitely after a successful check until Windows or the user signals. */
      void supervise(std::stop_token token) {
        std::unique_lock guard(lock);
        while (!token.stop_requested()) {
          reschedule = false;
          const auto now = clock::now();
          const bool once = settings.at("on_change") == true;
          if (process) {
            if (!once) {
              read_events();
            }
            const auto elapsed = now - launched;
            if (!running() || (once && elapsed >= 120s)) {
              finish(once, elapsed >= 120s);
              continue;
            }
            if (!once && cleanup_pending && elapsed > 30s) {
              cleanup_pending = !DeleteFileW(runtime.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND;
            }
            if (!once && elapsed > 5min) {
              retries = 0;
            }
          } else if (settings.at("enabled") == true) {
            if (once && changed <= now) {
              changed = clock::time_point::max();
              try {
                if (adapters(&settings) != addresses) {
                  retries = 0;
                  log("addressChanged");
                  trigger();
                }
              } catch (...) {
                failure("workerError");
              }
              continue;
            }
            if (retry <= now) {
              trigger();
              continue;
            }
          }
          auto until = process ? now + 500ms : std::min(changed, retry);
          if (until == clock::time_point::max()) {
            wake.wait(guard, token, [this] {
              return reschedule;
            });
          } else {
            wake.wait_until(guard, token, until, [this] {
              return reschedule;
            });
          }
        }
      }
    };

    /** @brief Own exactly one worker for this host process. */
    manager &instance() {
      static manager state;
      return state;
    }
  }  // namespace

  std::chrono::seconds retry_delay(unsigned attempt) {
    constexpr std::array delays {5s, 15s, 60s, 300s};
    return delays[std::min<size_t>(attempt, delays.size() - 1)];
  }

  void start() {
    try {
      auto &state = instance();
      std::lock_guard guard(state.lock);
      if (state.monitor.joinable()) {
        return;
      }
      if (NotifyUnicastIpAddressChange(AF_UNSPEC, manager::address_changed, &state, FALSE, &state.notification) != NO_ERROR) {
        state.notification = nullptr;
        state.log("watchFailed");
      }
      state.monitor = std::jthread([&state](std::stop_token token) {
        state.supervise(token);
      });
      if (state.settings.at("enabled").get<bool>()) {
        state.trigger();
      }
    } catch (...) {
      // An inaccessible DPAPI key or missing optional tool must not prevent streaming.
    }
  }

  json request(const std::string &action, const json &body) {
    auto &state = instance();
    std::unique_lock guard(state.lock);
    if (action == "check" && !state.checking) {
      // The configuration server has a single request loop. Never block it on external DNS.
      state.lookup = std::jthread([&state, groups = redact(state.settings).at("dnsconf")](std::stop_token token) {
        json result;
        try {
          result = answers(groups, token);
        } catch (...) {
          result = json::array();
        }
        std::lock_guard finish(state.lock);
        if (!token.stop_requested()) {
          state.records = std::move(result);
        }
        state.checking = false;
      });
      state.checking = true;
      state.records = nullptr;
    }
    if (action == "config" && !body.is_null()) {
      state.apply(normalize(body, state.settings));
    }
    if (action == "update") {
      require(state.settings.at("enabled").get<bool>());
      state.retries = 0;
      state.trigger();
    }
    json response = {{"running", state.running()}, {"enabled", state.settings.at("enabled")}, {"version", DDNS_GO_VERSION}, {"events", state.events}, {"installed", fs::exists(state.exe)}, {"onceInstalled", fs::exists(state.once_exe) && state.notification != nullptr}, {"outcome", state.outcome}, {"retrying", state.retry != manager::clock::time_point::max()}, {"on_change", state.settings.at("on_change")}};
    response["checking"] = state.checking;
    response["records"] = state.records;
    if (action == "config") {
      response["config"] = redact(state.settings);
      response["providers"] = providers;
      response["sources"] = sources;
      response["interfaces"] = adapters();
    }
    return response;
  }
}  // namespace ddns
