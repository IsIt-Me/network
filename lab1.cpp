#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <dirent.h>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

bool showDescriptors(const char* title, int socketFd, bool expectedOpen)
{
    DIR* directory = opendir("/proc/self/fd");
    if (directory == nullptr) {
        std::perror("opendir");
        return false;
    }

    bool success = true;
    const int listingFd = dirfd(directory);
    if (listingFd == -1) {
        std::perror("dirfd");
        success = false;
    }

    std::vector<std::pair<int, std::string>> rows;
    while (success) {
        errno = 0;
        const dirent* entry = readdir(directory);
        if (entry == nullptr) {
            if (errno != 0) {
                std::perror("readdir");
                success = false;
            }
            break;
        }

        const std::string_view name = entry->d_name;
        int fd = 0;
        const auto result = std::from_chars(name.data(), name.data() + name.size(), fd);
        if (result.ec != std::errc{} || result.ptr != name.data() + name.size()
            || fd == listingFd) {
            continue;
        }

        std::vector<char> target(256);
        for (;;) {
            const auto length = readlinkat(listingFd, entry->d_name, target.data(), target.size());
            if (length == -1) {
                std::perror("readlinkat");
                success = false;
                break;
            }
            if (static_cast<std::size_t>(length) < target.size()) {
                rows.emplace_back(fd, std::string(target.data(), length));
                break;
            }
            target.resize(target.size() * 2);
        }
    }

    if (closedir(directory) == -1) {
        std::perror("closedir");
        success = false;
    }
    if (!success) {
        return false;
    }

    std::sort(rows.begin(), rows.end());
    std::cout << '\n' << title << "\nFD\tTarget\n";
    bool socketFound = false;
    for (const auto& [fd, target] : rows) {
        std::cout << fd << '\t' << target << '\n';
        socketFound = socketFound || fd == socketFd;
    }

    if (socketFound != expectedOpen) {
        std::cerr << "Unexpected state of socket FD " << socketFd << '\n';
        return false;
    }
    if (!expectedOpen) {
        std::cout << "Socket FD " << socketFd << " released\n";
    }
    return true;
}

int main(int argc, char* argv[])
{
    const bool basic = argc == 2 && std::string_view(argv[1]) == "--basic";
    const bool medium = argc == 2 && std::string_view(argv[1]) == "--medium";
    const bool advanced = argc == 5
        || (argc == 6 && std::string_view(argv[5]) == "--bind");

    if (!basic && !medium && !advanced) {
        std::cerr << "Usage:\n"
                  << "  ./lab1 --basic\n"
                  << "  ./lab1 --medium\n"
                  << "  ./lab1 <AF_INET> <SOCK_STREAM|SOCK_DGRAM> <ip> <port> [--bind]\n";
        return EXIT_FAILURE;
    }

    const bool bindRequested = medium || argc == 6;
    const char* ip = basic ? "172.16.0.10" : "0.0.0.0";
    unsigned int port = basic ? 123 : 5353;
    int socketType = SOCK_DGRAM;

    if (advanced) {
        if (std::string_view(argv[1]) != "AF_INET") {
            std::cerr << "Unsupported domain: " << argv[1] << '\n';
            return EXIT_FAILURE;
        }

        const std::string_view type = argv[2];
        if (type == "SOCK_STREAM") {
            socketType = SOCK_STREAM;
        } else if (type != "SOCK_DGRAM") {
            std::cerr << "Invalid socket type: " << type << '\n';
            return EXIT_FAILURE;
        }

        ip = argv[3];
        const std::string_view portText = argv[4];
        const auto result = std::from_chars(portText.data(), portText.data() + portText.size(), port);
        if (result.ec != std::errc{} || result.ptr != portText.data() + portText.size()
            || port > 65535) {
            std::cerr << "Invalid port: " << portText << " (expected 0 to 65535)\n";
            return EXIT_FAILURE;
        }
    }

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<std::uint16_t>(port));

    const int parsed = inet_pton(AF_INET, ip, &address.sin_addr);
    if (parsed == 0) {
        std::cerr << "Invalid IPv4 address: " << ip << '\n';
        return EXIT_FAILURE;
    }
    if (parsed == -1) {
        std::perror("inet_pton");
        return EXIT_FAILURE;
    }

    const int fd = socket(AF_INET, socketType, 0);
    if (fd == -1) {
        std::perror("socket");
        return EXIT_FAILURE;
    }

    std::cout << "Socket FD: " << fd << '\n';
    std::cout << "Domain: AF_INET, type: "
              << (socketType == SOCK_DGRAM ? "SOCK_DGRAM (UDP)" : "SOCK_STREAM (TCP)") << '\n';

    bool success = true;
    if (bindRequested) {
        if (bind(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == -1) {
            const int error = errno;
            std::perror("bind");
            if (error == EADDRINUSE) {
                std::cerr << "EADDRINUSE: " << ip << ':' << port << " is already in use\n";
            }
            success = false;
        } else if (port == 0) {
            socklen_t addressSize = sizeof(address);
            if (getsockname(fd, reinterpret_cast<sockaddr*>(&address), &addressSize) == -1) {
                std::perror("getsockname");
                success = false;
            }
        }
    }

    if (success) {
        char ipText[INET_ADDRSTRLEN];
        if (inet_ntop(AF_INET, &address.sin_addr, ipText, sizeof(ipText)) == nullptr) {
            std::perror("inet_ntop");
            success = false;
        } else {
            const auto* portBytes = reinterpret_cast<const unsigned char*>(&address.sin_port);
            std::cout << (bindRequested ? "Bound address: " : "Address: ")
                      << ipText << ':' << ntohs(address.sin_port) << '\n';
            std::cout << "Port bytes in network order: "
                      << std::hex << std::uppercase << std::setfill('0')
                      << std::setw(2) << static_cast<unsigned>(portBytes[0]) << ' '
                      << std::setw(2) << static_cast<unsigned>(portBytes[1])
                      << std::dec << std::setfill(' ') << '\n';
        }
    }

    if (!basic && !showDescriptors("Open descriptors before close()", fd, true)) {
        success = false;
    }
    if (close(fd) == -1) {
        std::perror("close");
        return EXIT_FAILURE;
    }
    if (!basic && !showDescriptors("Open descriptors after close()", fd, false)) {
        success = false;
    }

    return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
