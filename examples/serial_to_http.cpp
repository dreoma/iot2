#include <nlohmann/json.hpp>

#include <charconv>
#include <cstdlib>
#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#else
#include <curl/curl.h>
#include <cerrno>
#include <fcntl.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace
{
constexpr std::size_t maxLineSize = 4096;

struct Options
{
    std::string port;
    std::string url = "http://127.0.0.1:8081/telemetry";
    std::int64_t deviceId = 0;
    int baud = 9600;
};

template <class Number>
Number positive(std::string_view value)
{
    Number number = 0;
    const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), number);
    if (error != std::errc{} || end != value.data() + value.size() || number <= 0)
        throw std::invalid_argument("Expected a positive integer");
    return number;
}

Options parseOptions(int argc, char** argv)
{
    Options options;
    for (int i = 1; i < argc; ++i)
    {
        std::string_view name = argv[i];
        if (++i == argc)
            throw std::invalid_argument("Missing value for " + std::string(name));
        std::string_view value = argv[i];
        if (name == "--port") options.port = value;
        else if (name == "--url") options.url = value;
        else if (name == "--device-id") options.deviceId = positive<std::int64_t>(value);
        else if (name == "--baud") options.baud = positive<int>(value);
        else throw std::invalid_argument("Unknown option: " + std::string(name));
    }
    if (options.port.empty() || !options.deviceId)
        throw std::invalid_argument("--port and --device-id are required");
    const std::string_view url = options.url;
    if (url.substr(0, 7) != "http://" && url.substr(0, 8) != "https://")
        throw std::invalid_argument("--url must use HTTP or HTTPS");
    return options;
}

#ifdef _WIN32
void checkWindows(BOOL result, const char* message)
{
    if (!result)
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), message);
}

class SerialPort
{
public:
    SerialPort(const std::string& port, int baud)
    {
        handle_ = CreateFileA(("\\\\.\\" + port).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                              OPEN_EXISTING, 0, nullptr);
        if (handle_ == INVALID_HANDLE_VALUE)
            checkWindows(FALSE, "Cannot open the serial port");
        try
        {
            DCB settings{};
            settings.DCBlength = sizeof(settings);
            checkWindows(GetCommState(handle_, &settings), "Cannot read serial settings");
            settings.BaudRate = static_cast<DWORD>(baud);
            settings.ByteSize = 8;
            settings.Parity = NOPARITY;
            settings.StopBits = ONESTOPBIT;
            settings.fBinary = TRUE;
            settings.fParity = settings.fOutxCtsFlow = settings.fOutxDsrFlow = FALSE;
            settings.fDsrSensitivity = settings.fOutX = settings.fInX = FALSE;
            settings.fDtrControl = DTR_CONTROL_ENABLE;
            settings.fRtsControl = RTS_CONTROL_ENABLE;
            checkWindows(SetCommState(handle_, &settings), "Cannot configure serial port");
            COMMTIMEOUTS timeouts{};
            timeouts.ReadIntervalTimeout = MAXDWORD;
            timeouts.ReadTotalTimeoutMultiplier = MAXDWORD;
            timeouts.ReadTotalTimeoutConstant = 2000;
            checkWindows(SetCommTimeouts(handle_, &timeouts), "Cannot set serial timeout");
        }
        catch (...)
        {
            CloseHandle(handle_);
            throw;
        }
    }
    ~SerialPort() { CloseHandle(handle_); }
    SerialPort(const SerialPort&) = delete;
    SerialPort& operator=(const SerialPort&) = delete;

    std::size_t read(char* buffer, std::size_t capacity) const
    {
        DWORD count = 0;
        checkWindows(ReadFile(handle_, buffer, static_cast<DWORD>(capacity), &count, nullptr),
                     "Cannot read from serial port");
        return count;
    }

private:
    HANDLE handle_;
};

class InternetHandle
{
public:
    explicit InternetHandle(HINTERNET handle) : handle_(handle)
    {
        checkWindows(handle_ != nullptr, "Cannot initialize HTTP request");
    }
    ~InternetHandle() { WinHttpCloseHandle(handle_); }
    InternetHandle(const InternetHandle&) = delete;
    InternetHandle& operator=(const InternetHandle&) = delete;
    HINTERNET get() const { return handle_; }

private:
    HINTERNET handle_;
};

class HttpSender
{
public:
    HttpSender(const std::string& url, const std::string& token)
        : session_(WinHttpOpen(L"IoT serial bridge/1.0", WINHTTP_ACCESS_TYPE_NO_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)),
          headers_(L"Content-Type: application/json\r\nAuthorization: Bearer " +
                   std::wstring(token.begin(), token.end()) + L"\r\n")
    {
        const std::wstring wideUrl(url.begin(), url.end());
        URL_COMPONENTS parts{};
        parts.dwStructSize = sizeof(parts);
        parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = DWORD(-1);
        checkWindows(WinHttpCrackUrl(wideUrl.c_str(), 0, 0, &parts), "Invalid HTTP URL");
        host_.assign(parts.lpszHostName, parts.dwHostNameLength);
        port_ = parts.nPort;
        if (parts.dwUrlPathLength) path_.assign(parts.lpszUrlPath, parts.dwUrlPathLength);
        if (path_.empty()) path_ = L"/";
        if (parts.dwExtraInfoLength) path_.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
        secure_ = parts.nScheme == INTERNET_SCHEME_HTTPS;
        checkWindows(WinHttpSetTimeouts(session_.get(), 10000, 10000, 10000, 10000),
                     "Cannot set HTTP timeouts");
    }

    long post(const std::string& body) const
    {
        InternetHandle connection(WinHttpConnect(session_.get(), host_.c_str(), port_, 0));
        InternetHandle request(WinHttpOpenRequest(connection.get(), L"POST", path_.c_str(),
            nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
            secure_ ? WINHTTP_FLAG_SECURE : 0));
        DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        checkWindows(WinHttpSetOption(request.get(), WINHTTP_OPTION_REDIRECT_POLICY,
                                     &redirect, sizeof(redirect)), "Cannot set HTTP redirect policy");
        const auto size = static_cast<DWORD>(body.size());
        checkWindows(WinHttpSendRequest(request.get(), headers_.c_str(), DWORD(-1),
                     const_cast<char*>(body.data()), size, size, 0), "HTTP send failed");
        checkWindows(WinHttpReceiveResponse(request.get(), nullptr), "HTTP receive failed");
        DWORD status = 0, length = sizeof(status);
        checkWindows(WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                     nullptr, &status, &length, nullptr), "Cannot read HTTP status");
        return status;
    }

private:
    InternetHandle session_;
    std::wstring headers_;
    std::wstring host_;
    std::wstring path_;
    INTERNET_PORT port_{};
    bool secure_{};
};
#else
speed_t serialSpeed(int baud)
{
    switch (baud)
    {
        case 50: return B50;
        case 75: return B75;
        case 110: return B110;
        case 134: return B134;
        case 150: return B150;
        case 200: return B200;
        case 300: return B300;
        case 600: return B600;
        case 1200: return B1200;
        case 1800: return B1800;
        case 2400: return B2400;
        case 4800: return B4800;
        case 9600: return B9600;
        case 19200: return B19200;
        case 38400: return B38400;
        case 57600: return B57600;
        case 115200: return B115200;
#ifdef B230400
        case 230400: return B230400;
#endif
#ifdef B460800
        case 460800: return B460800;
#endif
#ifdef B500000
        case 500000: return B500000;
#endif
#ifdef B576000
        case 576000: return B576000;
#endif
#ifdef B921600
        case 921600: return B921600;
#endif
#ifdef B1000000
        case 1000000: return B1000000;
        case 1152000: return B1152000;
        case 1500000: return B1500000;
        case 2000000: return B2000000;
        case 2500000: return B2500000;
        case 3000000: return B3000000;
        case 3500000: return B3500000;
        case 4000000: return B4000000;
#endif
        default: throw std::invalid_argument("Unsupported serial speed on this platform");
    }
}

class SerialPort
{
public:
    SerialPort(const std::string& port, int baud)
    {
        const auto speed = serialSpeed(baud);
        fd_ = open(port.c_str(), O_RDONLY | O_NOCTTY | O_CLOEXEC);
        if (fd_ == -1)
            throw std::system_error(errno, std::generic_category(), "Cannot open serial port");
        try
        {
            termios settings{};
            if (tcgetattr(fd_, &settings) == -1)
                throw std::system_error(errno, std::generic_category(), "Cannot read serial settings");
            cfmakeraw(&settings);
            settings.c_cflag |= CLOCAL | CREAD;
#ifdef CRTSCTS
            settings.c_cflag &= ~CRTSCTS;
#endif
            settings.c_cc[VMIN] = 0;
            settings.c_cc[VTIME] = 20;
            if (cfsetispeed(&settings, speed) == -1 || cfsetospeed(&settings, speed) == -1 ||
                tcsetattr(fd_, TCSANOW, &settings) == -1)
                throw std::system_error(errno, std::generic_category(), "Cannot configure serial port");
        }
        catch (...)
        {
            close(fd_);
            throw;
        }
    }
    ~SerialPort() { close(fd_); }
    SerialPort(const SerialPort&) = delete;
    SerialPort& operator=(const SerialPort&) = delete;

    std::size_t read(char* buffer, std::size_t capacity) const
    {
        ssize_t count;
        do { count = ::read(fd_, buffer, capacity); } while (count == -1 && errno == EINTR);
        if (count == -1)
            throw std::system_error(errno, std::generic_category(), "Cannot read from serial port");
        return static_cast<std::size_t>(count);
    }

private:
    int fd_;
};

class HttpSender
{
public:
    HttpSender(const std::string& url, const std::string& token)
        : headers_(curl_slist_append(nullptr, "Content-Type: application/json"), curl_slist_free_all),
          request_(curl_easy_init(), curl_easy_cleanup)
    {
        const auto authorization = "Authorization: Bearer " + token;
        if (!request_ || !headers_ || !curl_slist_append(headers_.get(), authorization.c_str()))
            throw std::runtime_error("Cannot initialize the HTTP client");
        curl_easy_setopt(request_.get(), CURLOPT_URL, url.c_str());
        curl_easy_setopt(request_.get(), CURLOPT_HTTPHEADER, headers_.get());
        curl_easy_setopt(request_.get(), CURLOPT_TIMEOUT, 10L);
        curl_easy_setopt(request_.get(), CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(request_.get(), CURLOPT_NOPROXY, "127.0.0.1,localhost");
        curl_easy_setopt(request_.get(), CURLOPT_WRITEFUNCTION,
            +[](char*, size_t size, size_t count, void*) { return size * count; });
    }

    long post(const std::string& body) const
    {
        curl_easy_setopt(request_.get(), CURLOPT_POSTFIELDS, body.data());
        curl_easy_setopt(request_.get(), CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
        if (curl_easy_perform(request_.get()) != CURLE_OK)
            throw std::runtime_error("HTTP request failed");
        long status = 0;
        curl_easy_getinfo(request_.get(), CURLINFO_RESPONSE_CODE, &status);
        return status;
    }

private:
    std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> headers_;
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> request_;
};
#endif

void sendMeasurement(const HttpSender& http, std::int64_t id, const std::string& line)
{
    auto fields = nlohmann::json::parse(line, nullptr, false);
    if (!fields.is_object())
    {
        std::cerr << "Invalid serial JSON skipped\n";
        return;
    }
    try
    {
        const auto body = nlohmann::json{{"device_id", id}, {"data", std::move(fields)}}.dump();
        const auto status = http.post(body);
        if (status < 200 || status >= 300)
            std::cerr << "Server rejected measurement: HTTP " << status << '\n';
    }
    catch (const std::runtime_error&)
    {
        std::cerr << "Server unavailable; measurement was not delivered\n";
    }
}

void forward(const Options& options, const std::string& token)
{
    const HttpSender http(options.url, token);
    const SerialPort port(options.port, options.baud);
    std::string pending;
    bool oversized = false;
    char buffer[1024];
    while (true)
    {
        const auto count = port.read(buffer, sizeof(buffer));
        for (std::size_t i = 0; i < count; ++i)
        {
            if (buffer[i] == '\n')
            {
                if (!oversized && pending.size() < maxLineSize)
                    sendMeasurement(http, options.deviceId, pending);
                else
                    std::cerr << "Oversized serial line skipped\n";
                pending.clear();
                oversized = false;
            }
            else if (!oversized)
            {
                if (pending.size() < maxLineSize) pending.push_back(buffer[i]);
                else oversized = true;
            }
        }
    }
}
}

int main(int argc, char** argv)
{
    try
    {
        if (argc == 2 && std::string_view(argv[1]) == "--help")
        {
            std::cout << "Usage: serial_to_http --port COM7|/dev/ttyUSB0 --device-id ID [--baud RATE] [--url URL]\n";
            return 0;
        }
        const auto options = parseOptions(argc, argv);
        const auto* secret = std::getenv("IOT_DEVICE_TOKEN");
        const std::string token = secret ? secret : "";
        if (token.size() != 64 || token.find_first_not_of("0123456789abcdef") != std::string::npos)
            throw std::invalid_argument("IOT_DEVICE_TOKEN must be a 64-character lowercase hex device token");
        forward(options, token);
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
