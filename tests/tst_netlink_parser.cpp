#include "core/NetlinkSockDiag.h"

#include <QTest>

#include <linux/inet_diag.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <linux/sock_diag.h>
#include <linux/tcp.h>

#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <vector>

using namespace sysmon;

namespace {

void appendBytes(std::vector<std::uint8_t>& buf, const void* src, std::size_t len) {
    const auto* bytes = static_cast<const std::uint8_t*>(src);
    buf.insert(buf.end(), bytes, bytes + len);
}

void appendPadding(std::vector<std::uint8_t>& buf, std::size_t targetSize) {
    if (targetSize > buf.size()) {
        buf.resize(targetSize, 0);
    }
}

void appendControlMsg(std::vector<std::uint8_t>& buf,
                      std::uint16_t type,
                      std::uint32_t seq) {
    nlmsghdr nlh{};
    nlh.nlmsg_len = sizeof(nlmsghdr);
    nlh.nlmsg_type = type;
    nlh.nlmsg_seq = seq;
    appendBytes(buf, &nlh, sizeof(nlh));
    appendPadding(buf, NLMSG_ALIGN(buf.size()));
}

void appendDiagMsg(std::vector<std::uint8_t>& buf,
                   std::uint32_t seq,
                   std::uint32_t inode,
                   std::uint64_t rxBytes,
                   std::uint64_t txSent,
                   std::uint64_t txAcked = 0) {
    const std::size_t start = buf.size();

    tcp_info tinfo{};
    tinfo.tcpi_bytes_received = rxBytes;
    tinfo.tcpi_bytes_sent = txSent;
    tinfo.tcpi_bytes_acked = txAcked;

    const std::size_t rtaHdrLen = RTA_ALIGN(sizeof(rtattr));
    const std::size_t rtaTotalLen = rtaHdrLen + sizeof(tcp_info);
    const std::size_t rtaAlignedLen = RTA_ALIGN(rtaTotalLen);

    const std::size_t nlhAligned = NLMSG_ALIGN(sizeof(nlmsghdr));
    const std::size_t diagAligned = NLMSG_ALIGN(sizeof(inet_diag_msg));
    const std::size_t msgLen = nlhAligned + diagAligned + rtaAlignedLen;

    buf.resize(start + NLMSG_ALIGN(msgLen), 0);

    nlmsghdr nlh{};
    nlh.nlmsg_len = static_cast<std::uint32_t>(msgLen);
    nlh.nlmsg_type = SOCK_DIAG_BY_FAMILY;
    nlh.nlmsg_seq = seq;
    std::memcpy(buf.data() + start, &nlh, sizeof(nlh));

    inet_diag_msg diag{};
    diag.idiag_inode = inode;
    std::memcpy(buf.data() + start + nlhAligned, &diag, sizeof(diag));

    rtattr rta{};
    rta.rta_len = static_cast<unsigned short>(rtaTotalLen);
    rta.rta_type = INET_DIAG_INFO;
    const std::size_t rtaPos = start + nlhAligned + diagAligned;
    std::memcpy(buf.data() + rtaPos, &rta, sizeof(rta));
    std::memcpy(buf.data() + rtaPos + rtaHdrLen, &tinfo, sizeof(tinfo));
}

} // namespace

class TestNetlinkParser : public QObject {
    Q_OBJECT

private slots:
    void truncatedAndMalformedHeaders() {
        std::unordered_map<std::uint64_t, NetlinkSockDiag::InodeCounters> out;

        // Null and empty buffers
        QCOMPARE(NetlinkSockDiag::parseNetlinkBuffer(nullptr, 0, 1, out),
                 NetlinkSockDiag::ParseStatus::Continue);
        QVERIFY(out.empty());

        // Truncated nlmsghdr (smaller than sizeof(nlmsghdr))
        std::vector<std::uint8_t> shortBuf(sizeof(nlmsghdr) - 1, 0xAA);
        QCOMPARE(NetlinkSockDiag::parseNetlinkBuffer(shortBuf.data(), shortBuf.size(), 1, out),
                 NetlinkSockDiag::ParseStatus::Continue);
        QVERIFY(out.empty());

        // nlmsg_len < sizeof(nlmsghdr)
        std::vector<std::uint8_t> badLenBuf(sizeof(nlmsghdr), 0);
        nlmsghdr nlh{};
        nlh.nlmsg_len = 4;
        nlh.nlmsg_type = NLMSG_DONE;
        nlh.nlmsg_seq = 1;
        std::memcpy(badLenBuf.data(), &nlh, sizeof(nlh));
        QCOMPARE(NetlinkSockDiag::parseNetlinkBuffer(badLenBuf.data(), badLenBuf.size(), 1, out),
                 NetlinkSockDiag::ParseStatus::Continue);

        // nlmsg_len exceeds buffer length
        nlh.nlmsg_len = 1024;
        std::memcpy(badLenBuf.data(), &nlh, sizeof(nlh));
        QCOMPARE(NetlinkSockDiag::parseNetlinkBuffer(badLenBuf.data(), badLenBuf.size(), 1, out),
                 NetlinkSockDiag::ParseStatus::Continue);
        QVERIFY(out.empty());
    }

    void controlMessagesDoneAndError() {
        std::unordered_map<std::uint64_t, NetlinkSockDiag::InodeCounters> out;

        std::vector<std::uint8_t> doneBuf;
        appendControlMsg(doneBuf, NLMSG_DONE, 42);
        QCOMPARE(NetlinkSockDiag::parseNetlinkBuffer(doneBuf.data(), doneBuf.size(), 42, out),
                 NetlinkSockDiag::ParseStatus::Done);

        std::vector<std::uint8_t> errBuf;
        appendControlMsg(errBuf, NLMSG_ERROR, 42);
        QCOMPARE(NetlinkSockDiag::parseNetlinkBuffer(errBuf.data(), errBuf.size(), 42, out),
                 NetlinkSockDiag::ParseStatus::Error);
    }

    void sequenceMismatchIgnored() {
        std::unordered_map<std::uint64_t, NetlinkSockDiag::InodeCounters> out;
        std::vector<std::uint8_t> buf;

        // Stale packets with wrong sequence numbers must be ignored (including stale NLMSG_ERROR/DONE)
        appendDiagMsg(buf, 10, 9999, 5000, 6000);
        appendControlMsg(buf, NLMSG_ERROR, 10);
        appendControlMsg(buf, NLMSG_DONE, 11);

        // Matching sequence packet + DONE
        appendDiagMsg(buf, 77, 12345, 4096, 8192);
        appendControlMsg(buf, NLMSG_DONE, 77);

        const auto status = NetlinkSockDiag::parseNetlinkBuffer(buf.data(), buf.size(), 77, out);
        QCOMPARE(status, NetlinkSockDiag::ParseStatus::Done);
        QCOMPARE(out.size(), std::size_t{1});
        QVERIFY(out.find(9999) == out.end());
        QVERIFY(out.find(12345) != out.end());
        QCOMPARE(out[12345].rxBytes, 4096ULL);
        QCOMPARE(out[12345].txBytes, 8192ULL);
    }

    void txAckedFallbackAndTruncatedAttribute() {
        std::unordered_map<std::uint64_t, NetlinkSockDiag::InodeCounters> out;
        std::vector<std::uint8_t> buf;

        // txSent == 0 -> falls back to tcpi_bytes_acked
        appendDiagMsg(buf, 5, 7001, 1111, 0, 2222);
        const auto status = NetlinkSockDiag::parseNetlinkBuffer(buf.data(), buf.size(), 5, out);
        QCOMPARE(status, NetlinkSockDiag::ParseStatus::Continue);
        QCOMPARE(out[7001].rxBytes, 1111ULL);
        QCOMPARE(out[7001].txBytes, 2222ULL);

        // Truncated rtattr inside valid nlmsg must not crash or read out of bounds
        std::vector<std::uint8_t> truncRta;
        const std::size_t nlhAligned = NLMSG_ALIGN(sizeof(nlmsghdr));
        const std::size_t diagAligned = NLMSG_ALIGN(sizeof(inet_diag_msg));
        const std::size_t totalLen = nlhAligned + diagAligned + sizeof(rtattr);
        truncRta.resize(NLMSG_ALIGN(totalLen), 0);

        nlmsghdr nlh{};
        nlh.nlmsg_len = static_cast<std::uint32_t>(totalLen);
        nlh.nlmsg_type = SOCK_DIAG_BY_FAMILY;
        nlh.nlmsg_seq = 6;
        std::memcpy(truncRta.data(), &nlh, sizeof(nlh));

        inet_diag_msg diag{};
        diag.idiag_inode = 8002;
        std::memcpy(truncRta.data() + nlhAligned, &diag, sizeof(diag));

        rtattr rta{};
        rta.rta_type = INET_DIAG_INFO;
        rta.rta_len = 512; // claims more bytes than message contains
        std::memcpy(truncRta.data() + nlhAligned + diagAligned, &rta, sizeof(rta));

        out.clear();
        QCOMPARE(NetlinkSockDiag::parseNetlinkBuffer(truncRta.data(), truncRta.size(), 6, out),
                 NetlinkSockDiag::ParseStatus::Continue);
        QVERIFY(out.empty());
    }
};

QTEST_APPLESS_MAIN(TestNetlinkParser)
#include "tst_netlink_parser.moc"
