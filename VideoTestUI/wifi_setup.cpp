#include <Arduino.h>
#include <DNSServer.h>
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>
#include <esp_random.h>
#include "wifi_setup.h"

static Preferences kept;
static String ssid, pass, options, say = "Not set up yet";
static char code[64], ap_pass[9];
static String found[20];
static int found_count;
static WebServer *page;
static DNSServer *names;
static bool trying;
static uint32_t since;

// Network names come from other people's routers, so nothing in one may act as part of the page.
static String safe(const String &s)
{
    String out;
    for (char c : s) {
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else if (c == '"') out += "&quot;";
        else if (c == '\'') out += "&#39;";
        else out += c;
    }
    return out;
}

static const char TOP[] = "<!doctype html><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'><title>VideoTestUI</title>"
    "<style>body{font:18px system-ui;background:#141414;color:#eee;max-width:420px;margin:0 auto;padding:24px}label{display:block;margin:20px 0 6px}"
    "select,input,button{font:inherit;width:100%;box-sizing:border-box;padding:14px;border-radius:10px;border:1px solid #555;background:#222;color:#fff}"
    "button{background:#ffcc14;color:#141414;font-weight:700;border:0;margin-top:28px}</style>";

static void show_form(void)
{
    page->send(200, "text/html", String(TOP) + "<h1>Join your Wi-Fi</h1><form method=post action=/save><label for=n>Your Wi-Fi</label><select id=n name=n>" + options +
        "</select><label for=p>Its password</label><input id=p name=p type=password autocomplete=off><button>Save</button></form><p>Your 2.4 GHz network is the one the board can use.</p>");
}

static void join(void)
{
    trying = true;
    since = millis();
    say = "Joining " + ssid + "...";
    WiFi.mode(page ? WIFI_AP_STA : WIFI_STA);
    WiFi.setSleep(false);
    WiFi.setAutoReconnect(true);
    WiFi.begin(ssid.c_str(), pass.length() ? pass.c_str() : NULL);
}

static void take_form(void)
{
    String n = page->arg("n"), p = page->arg("p");
    if (!n.length() || n.length() > 32 || p.length() > 63) { show_form(); return; }
    page->send(200, "text/html", String(TOP) + "<h1>Thank you</h1><p>Now look at the board's screen.</p>");
    ssid = n;
    pass = p;
    join();
}

void wifi_setup_begin(void)
{
    kept.begin("videotest", false);
    ssid = kept.getString("ssid", "");
    pass = kept.getString("pass", "");
    WiFi.persistent(false);
    if (!ssid.length()) return;
    join();
}

int wifi_setup_look(void)
{
    trying = false;
    WiFi.mode(page ? WIFI_AP_STA : WIFI_STA);
    WiFi.disconnect();
    say = "Looking for networks...";
    int n = WiFi.scanNetworks(); // strongest first
    found_count = 0;
    for (int i = 0; i < n && found_count < 20; i++) {
        String s = WiFi.SSID(i);
        bool had = !s.length();
        for (int k = 0; k < found_count; k++) had |= found[k] == s;
        if (!had) found[found_count++] = s;
    }
    WiFi.scanDelete();
    say = found_count ? "" : "No networks were found";
    Serial.printf("Wi-Fi: %d networks found\n", found_count);
    return found_count;
}

const char *wifi_setup_network(int i) { return i >= 0 && i < found_count ? found[i].c_str() : ""; }

void wifi_setup_join(const char *name, const char *password)
{
    ssid = name;
    pass = password;
    WiFi.disconnect();
    join();
}

void wifi_setup_open(void)
{
    if (page) return;
    snprintf(ap_pass, sizeof(ap_pass), "%08lu", (unsigned long)(esp_random() % 100000000));
    snprintf(code, sizeof(code), "WIFI:T:WPA;S:VideoTestUI;P:%s;;", ap_pass);
    wifi_setup_look();
    options = "";
    for (int i = 0; i < found_count; i++) options += "<option value=\"" + safe(found[i]) + "\">" + safe(found[i]) + "</option>";
    WiFi.mode(WIFI_AP_STA);
    WiFi.setSleep(false);
    WiFi.softAP("VideoTestUI", ap_pass);
    names = new DNSServer();
    names->start(53, "*", WiFi.softAPIP());
    page = new WebServer(80);
    page->on("/save", HTTP_POST, take_form);
    page->onNotFound([]() { // a phone asks for its own test address: send it to the page
        if (page->uri() == "/") { show_form(); return; }
        page->sendHeader("Location", "http://" + WiFi.softAPIP().toString() + "/");
        page->send(302, "text/plain", "");
    });
    page->begin();
    say = String("Waiting for your phone. Password: ") + ap_pass;
}

void wifi_setup_close(void)
{
    if (page) {
        page->stop();
        names->stop();
        delete page;
        delete names;
        page = NULL;
        names = NULL;
        say = "Not set up yet";
        WiFi.softAPdisconnect(true);
        WiFi.mode(WIFI_STA);
    }
    if (wifi_setup_online()) say = "Joined " + WiFi.SSID();
    else if (ssid.length() && !trying) join();
}

void wifi_setup_poll(void)
{
    if (page) {
        names->processNextRequest();
        page->handleClient();
    }
    if (!trying) return;
    if (wifi_setup_online()) {
        trying = false;
        say = "Joined " + ssid;
        if (kept.getString("ssid", "") != ssid || kept.getString("pass", "") != pass) {
            kept.putString("ssid", ssid);
            kept.putString("pass", pass);
        }
        Serial.println("Wi-Fi: joined, address " + WiFi.localIP().toString());
    } else if (millis() - since > 20000) {
        trying = page == NULL; // with a saved network, keep trying quietly
        since = millis();
        say = "Could not join " + ssid + ". Check the password and try again.";
        Serial.printf("Wi-Fi: could not join, status %d\n", (int)WiFi.status());
    }
}

bool wifi_setup_saved(void) { return ssid.length() > 0; }
bool wifi_setup_online(void) { return WiFi.status() == WL_CONNECTED; }
const char *wifi_setup_code(void) { return code; }
const char *wifi_setup_say(void) { return say.c_str(); }
int wifi_setup_signal(void) { return WiFi.RSSI(); }
