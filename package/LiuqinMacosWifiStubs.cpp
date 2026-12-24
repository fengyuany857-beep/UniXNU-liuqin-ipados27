// SPDX-License-Identifier: BSD-2-Clause-Patent
// macOS 27.3 on liuqin: the symbols the macOS kernel link needs and this board does not provide yet.
//
// WifiNet.cpp on macOS (XNU_TARGET_OS_OSX) is carried by ShengEthernet (an IOEthernetController of the
// original IONetworkingFamily), which the sheng device repository builds; this repository has no such
// controller yet, and Wi-Fi is not available on macOS here for now. Without an Ethernet controller
// WifiNet.cpp's own path waits for one and then gives up with a log line, so these report "no controller".
// On iPadOS the macros are not in effect and WifiNet.cpp makes its own ifnet.
#include <sys/types.h>
#include <net/kpi_interface.h>

extern "C" {
bool sheng_ethernet_wifi_attach(int (*output)(mbuf_t), int (*request)(unsigned long, void *),
                                int (*kernelRequest)(unsigned long, void *, void *, uint32_t)) {
  (void)output; (void)request; (void)kernelRequest;
  return false;   // no Ethernet controller carries the module's frames
}
void sheng_ethernet_wifi_link(bool up) { (void)up; }
ifnet_t sheng_ethernet_ifnet(void) { return nullptr; }
}
