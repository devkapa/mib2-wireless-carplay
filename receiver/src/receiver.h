#ifndef RECEIVER_H
#define RECEIVER_H
/* Start the stock AirPlay receiver (libairplay.so) inside this process, using
 * the sequence proven by w4probe v10 on the unit (deviceID / interfaceName /
 * model properties, startServer control verb, listener on :5000 confirmed).
 * Returns 0 if the server was created and started. A thread then pumps the
 * CoreFoundation run loop; that part is NOT yet proven on the car. */
int receiver_start(const u8 mac[6], const char *ifname);
#endif
