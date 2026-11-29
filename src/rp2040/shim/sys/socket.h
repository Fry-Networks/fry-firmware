#pragma once
// wireguardif.c includes <sys/socket.h> on every non-ESP8266, non-LibreTiny target but needs only lwIP's types, which lwip/netif.h and
// lwip/udp.h already bring. newlib for arm-none-eabi has no such header, so this is an intentionally empty stand-in.
