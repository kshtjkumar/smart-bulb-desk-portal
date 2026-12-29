#pragma once

#include <NetworkClient.h>
#include <lwip/sockets.h>

#include <cstdint>

/**
 * Workaround for Arduino-ESP32 NetworkClient::connected() returning true on clean
 * peer TCP FIN (recv(..., MSG_PEEK) == 0). Always checks client.available() first
 * so buffered unread bytes in NetworkClientRxBuffer are never discarded on EOF.
 */
inline bool isTcpPeerClosed(NetworkClient& client) {
  if (client.available() > 0) {
    return false;
  }
  if (!client.connected()) {
    return true;
  }
  const int sockFd = client.fd();
  if (sockFd < 0) {
    return true;
  }
  uint8_t dummy = 0;
  const int res = lwip_recv(sockFd, &dummy, 1, MSG_DONTWAIT | MSG_PEEK);
  return (res == 0);
}
