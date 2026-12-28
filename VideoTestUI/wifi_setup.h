// Joins your Wi-Fi. The first time, a phone scans a code on the screen and gives it the password.
#pragma once

void wifi_setup_begin(void); // joins the saved network, if there is one
void wifi_setup_poll(void);

void wifi_setup_open(void);  // starts the board's own network and page, for the phone
void wifi_setup_close(void);

bool wifi_setup_saved(void);
bool wifi_setup_online(void);
// The same from the board's own screen.
int wifi_setup_look(void);             // finds the networks. Takes a few seconds
const char *wifi_setup_network(int i);
void wifi_setup_join(const char *name, const char *password);

const char *wifi_setup_code(void); // what the phone scans
const char *wifi_setup_say(void);  // how it is going, in words
int wifi_setup_signal(void);       // dBm
