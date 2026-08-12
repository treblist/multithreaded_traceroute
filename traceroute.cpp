#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <netinet/ip_icmp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

using Clock = std::chrono::steady_clock;

static const int MAX_HOPS = 30;
static const int SAMPLES_PER_HOP = 3;
static const int TOTAL_PROBES = MAX_HOPS * SAMPLES_PER_HOP;
static const std::chrono::milliseconds GLOBAL_TIMEOUT(2000);
static const std::chrono::milliseconds HOP_TIMEOUT(200);

struct ProbeInfo
{
    int ttl;
    int sample;
    Clock::time_point sent_at;
    bool replied = false;
    double rtt_ms = 0.0;
    std::string from;
};

static u_int16_t calculate_checksum(const void* data, size_t length)
{
    u_int32_t sum = 0;
    const u_int16_t* ptr = static_cast<const u_int16_t*>(data);

    while (length > 1)
    {
        sum += *ptr++;
        length -= 2;
    }
    if (length > 0)
    {
        sum += *reinterpret_cast<const u_int8_t*>(ptr);
    }
    while (sum >> 16)
    {
        sum = (sum & 0xFFFF) + (sum >> 16);
    }
    return static_cast<u_int16_t>(~sum);
}

int main(int argc, char* argv[])
{
    if (argc < 2)
    {
        std::cerr << "usage: " << argv[0] << " <hostname|ip>\n";
        return 1;
    }

    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_RAW;
    hints.ai_protocol = IPPROTO_ICMP;

    struct addrinfo* ai = nullptr;
    if (getaddrinfo(argv[1], nullptr, &hints, &ai) != 0 || ai == nullptr)
    {
        std::cerr << "cannot resolve \"" << argv[1] << "\"\n";
        return 1;
    }
    sockaddr_in dest;
    std::memcpy(&dest, ai->ai_addr, sizeof(dest));
    char dest_ip[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &dest.sin_addr, dest_ip, sizeof(dest_ip));
    freeaddrinfo(ai);

    // Single raw socket for sending and receiving
    int fd = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP);
    if (fd < 0)
    {
        std::cerr << "socket: " << std::strerror(errno)
                  << " (raw sockets need root: run with sudo)\n";
        return 1;
    }
    int fl = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, fl | O_NONBLOCK);

    const u_int16_t ident = static_cast<u_int16_t>(getpid() & 0xffff);

    // probe table: seq -> ProbeInfo (seq starts at 1)
    std::vector<ProbeInfo> probes(TOTAL_PROBES + 1);

    std::cout << "traceroute to " << argv[1] << " (" << dest_ip
              << "), " << MAX_HOPS << " hops max, "
              << SAMPLES_PER_HOP << " probes/hop, async fire-all\n";
    std::cout << std::flush;

    for (int ttl = 1; ttl <= MAX_HOPS; ++ttl)
    {
        for (int s = 0; s < SAMPLES_PER_HOP; ++s)
        {
            int seq = (ttl - 1) * SAMPLES_PER_HOP + s + 1;
            probes[seq] = {ttl, s, {}, false, 0.0, ""};

            setsockopt(fd, IPPROTO_IP, IP_TTL, &ttl, sizeof(ttl));

            char packet[sizeof(icmphdr) + sizeof(Clock::time_point)] = {};
            icmphdr* icmp = reinterpret_cast<icmphdr*>(packet);
            icmp->type = ICMP_ECHO;
            icmp->code = 0;
            icmp->un.echo.id = htons(ident);
            icmp->un.echo.sequence = htons(static_cast<u_int16_t>(seq));
            Clock::time_point sent = Clock::now();
            probes[seq].sent_at = sent;
            std::memcpy(packet + sizeof(icmphdr), &sent, sizeof(sent));
            icmp->checksum = calculate_checksum(packet, sizeof(packet));
            sendto(fd, packet, sizeof(packet), 0,
                   reinterpret_cast<const sockaddr*>(&dest), sizeof(dest));
        }
    }

    std::cout << "fired " << TOTAL_PROBES << " probes, collecting...\n";
    std::cout << std::flush;

    int replies = 0;
    int dest_ttl = -1;
    auto start = Clock::now();

    while (Clock::now() - start < GLOBAL_TIMEOUT)
    {
        if (dest_ttl >= 0)
        {
            bool resolved = true;
            auto now = Clock::now();

            for (int seq = 1; seq <= dest_ttl * SAMPLES_PER_HOP; ++seq)
            {
                if (!probes[seq].replied && (now - probes[seq].sent_at < HOP_TIMEOUT))
                {
                    resolved = false;
                    break;
                }
            }

            if (resolved)
            {
                break;
            }
        }

        struct pollfd pfd = {fd, POLLIN, 0};
        int pr = poll(&pfd, 1, 10);
        if (pr <= 0)
        {
            continue;
        }

        char buf[2048];
        sockaddr_in from;
        socklen_t fromlen = sizeof(from);
        ssize_t n = recvfrom(fd, buf, sizeof(buf), 0,
                             reinterpret_cast<sockaddr*>(&from), &fromlen);
        if (n <= 0)
        {
            // std::cout << "recvfrom failed\n";
            continue;
        }

        if (static_cast<size_t>(n) < sizeof(iphdr))
        {
            // std::cout << "short packet\n";
            continue;
        }
        const iphdr* ip = reinterpret_cast<const iphdr*>(buf);
        size_t ip_len = ip->ihl * 4;
        if (ip_len < sizeof(iphdr) || static_cast<size_t>(n) < ip_len + sizeof(icmphdr))
        {
            // std::cout << "bad ip len\n";
            continue;
        }

        const icmphdr* icmp =
            reinterpret_cast<const icmphdr*>(reinterpret_cast<const u_int8_t*>(buf) + ip_len);

        u_int16_t rseq = 0;
        if (icmp->type == ICMP_TIME_EXCEEDED)
        {
            const u_int8_t* inner =
                reinterpret_cast<const u_int8_t*>(buf) + ip_len + sizeof(icmphdr);
            if (static_cast<size_t>(n) <
                ip_len + sizeof(icmphdr) + sizeof(iphdr) + sizeof(icmphdr))
            {
                // std::cout << "bad TIME_EXCEEDED len\n";
                continue;
            }
            const iphdr* orig_ip = reinterpret_cast<const iphdr*>(inner);
            if (orig_ip->protocol != IPPROTO_ICMP)
            {
                // std::cout << "not icmp\n";
                continue;
            }
            size_t orig_ip_len = orig_ip->ihl * 4;
            if (orig_ip_len < sizeof(iphdr))
            {
                // std::cout << "bad orig ip len\n";
                continue;
            }
            const icmphdr* orig_icmp =
                reinterpret_cast<const icmphdr*>(inner + orig_ip_len);
            if (ntohs(orig_icmp->un.echo.id) != ident)
            {
                continue;
            }
            rseq = ntohs(orig_icmp->un.echo.sequence);
        }
        else if (icmp->type == ICMP_ECHOREPLY)
        {
            if (ntohs(icmp->un.echo.id) != ident)
            {
                continue;
            }
            rseq = ntohs(icmp->un.echo.sequence);
        }
        else
        {
            continue;
        }

        if (rseq < 1 || rseq > TOTAL_PROBES)
        {
            continue;
        }

        auto& p = probes[rseq];
        if (p.replied)
        {
            continue;
        }

        char from_ip[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &from.sin_addr, from_ip, sizeof(from_ip));

        p.replied = true;
        p.rtt_ms =
            std::chrono::duration<double, std::milli>(Clock::now() - p.sent_at).count();
        p.from = from_ip;
        ++replies;

        if (icmp->type == ICMP_ECHOREPLY && std::string(from_ip) == dest_ip)
        {
            if (dest_ttl < 0 || p.ttl < dest_ttl)
            {
                dest_ttl = p.ttl;
            }
        }
    }

    int max_ttl = dest_ttl >= 0 ? dest_ttl : MAX_HOPS;
    for (int ttl = 1; ttl <= max_ttl; ++ttl)
    {
        std::cout << std::setw(2) << ttl << "  ";
        bool any = false;
        std::string addr = "?";
        for (int s = 0; s < SAMPLES_PER_HOP; ++s)
        {
            int seq = (ttl - 1) * SAMPLES_PER_HOP + s + 1;
            const auto& p = probes[seq];
            if (p.replied)
            {
                any = true;
                addr = p.from;
                std::cout << std::setw(6) << std::fixed << std::setprecision(1)
                          << p.rtt_ms << " ms  ";
            }
            else
            {
                std::cout << std::setw(9) << "*";
            }
        }
        if (any)
        {
            std::cout << "  " << addr;
        }
        std::cout << "\n";
    }

    close(fd);
    return 0;
}