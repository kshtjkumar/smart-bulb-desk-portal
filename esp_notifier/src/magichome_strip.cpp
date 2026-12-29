#include "magichome_strip.h"
#include "net_eof_utils.h"

#include <algorithm>

uint32_t Esp32MagicHomeTransport::millis() const {
  return ::millis();
}

void Esp32MagicHomeTransport::delayMs(uint32_t ms) {
  ::delay(ms);
}

bool Esp32MagicHomeTransport::isWifiConnected() const {
  return WiFi.status() == WL_CONNECTED;
}

bool Esp32MagicHomeTransport::getLocalIp(uint8_t outOctets[4]) const {
  if (!outOctets) {
    return false;
  }
  const IPAddress local = WiFi.localIP();
  for (int i = 0; i < 4; ++i) {
    outOctets[i] = local[i];
  }
  return local[0] != 0U;
}

bool Esp32MagicHomeTransport::getBroadcastIp(uint8_t outOctets[4]) const {
  if (!outOctets) {
    return false;
  }
  const IPAddress bcast = WiFi.broadcastIP();
  for (int i = 0; i < 4; ++i) {
    outOctets[i] = bcast[i];
  }
  return bcast[0] != 0U;
}

bool Esp32MagicHomeTransport::tcpConnect(const uint8_t ip[4], uint16_t port, uint32_t timeoutMs) {
  if (!ip) {
    return false;
  }
  tcpClose();
  client_.setTimeout(MagicHomeStripClient::kTcpReadTimeoutMs);
  const IPAddress addr(ip[0], ip[1], ip[2], ip[3]);
  if (!client_.connect(addr, port, static_cast<int32_t>(timeoutMs))) {
    client_.stop();
    return false;
  }
  client_.setNoDelay(true);
  return true;
}

bool Esp32MagicHomeTransport::tcpIsOpen() {
  return !isTcpPeerClosed(client_);
}

size_t Esp32MagicHomeTransport::tcpWrite(const uint8_t* data, size_t len) {
  if (!data || len == 0U || !client_.connected()) {
    return 0U;
  }
  const size_t written = client_.write(data, len);
  client_.flush();
  return written;
}

int Esp32MagicHomeTransport::tcpAvailable() {
  return client_.available();
}

int Esp32MagicHomeTransport::tcpReadByte() {
  return client_.read();
}

void Esp32MagicHomeTransport::tcpClose() {
  client_.stop();
}

bool Esp32MagicHomeTransport::udpBegin() {
  udpStop();
  udpOpen_ = (udp_.begin(0) != 0);
  return udpOpen_;
}

bool Esp32MagicHomeTransport::udpSend(const uint8_t destIp[4],
                                      uint16_t port,
                                      const uint8_t* data,
                                      size_t len) {
  if (!udpOpen_ || !destIp || !data || len == 0U) {
    return false;
  }
  const IPAddress dest(destIp[0], destIp[1], destIp[2], destIp[3]);
  if (udp_.beginPacket(dest, port) == 0) {
    return false;
  }
  if (udp_.write(data, len) != len) {
    return false;
  }
  return udp_.endPacket() == 1;
}

int Esp32MagicHomeTransport::udpReadPacket(uint8_t* buf, size_t maxLen, uint8_t outRemoteIp[4]) {
  if (!udpOpen_ || !buf || maxLen == 0U || !outRemoteIp) {
    return 0;
  }
  const int pktSize = udp_.parsePacket();
  if (pktSize <= 0) {
    return 0;
  }
  const IPAddress rem = udp_.remoteIP();
  for (int i = 0; i < 4; ++i) {
    outRemoteIp[i] = rem[i];
  }
  const size_t toRead = std::min<size_t>(static_cast<size_t>(pktSize), maxLen);
  const int got = udp_.read(buf, toRead);
  udp_.clear();
  return (got > 0) ? got : 0;
}

void Esp32MagicHomeTransport::udpStop() {
  if (udpOpen_) {
    udp_.stop();
    udpOpen_ = false;
  }
}
