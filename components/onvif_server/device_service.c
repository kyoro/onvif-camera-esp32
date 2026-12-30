// SPDX-License-Identifier: Apache-2.0
#include <string.h>
#include <time.h>

#include "esp_app_desc.h"
#include "esp_netif.h"
#include "network_manager.h"
#include "onvif_events.h"
#include "onvif_internal.h"

static void device_caps(xml_out_t *o)
{
    xml_raw(o, "<tds:Capabilities><tds:Network IPFilter=\"false\" ZeroConfiguration=\"false\" IPVersion6=\"false\" DynDNS=\"false\""
               " Dot11Configuration=\"false\" HostnameFromDHCP=\"false\" NTP=\"1\"/>"
               "<tds:Security TLS1.0=\"false\" TLS1.1=\"false\" TLS1.2=\"false\" OnboardKeyGeneration=\"false\" AccessPolicyConfig=\"false\""
               " DefaultAccessPolicy=\"true\" Dot1X=\"false\" RemoteUserHandling=\"false\" X.509Token=\"false\" SAMLToken=\"false\""
               " KerberosToken=\"false\" UsernameToken=\"true\" HttpDigest=\"true\" RELToken=\"false\" MaxUsers=\"1\"/>"
               "<tds:System DiscoveryResolve=\"true\" DiscoveryBye=\"true\" RemoteDiscovery=\"false\" SystemBackup=\"false\""
               " SystemLogging=\"false\" FirmwareUpgrade=\"false\"/></tds:Capabilities>");
}
void onvif_media_caps(xml_out_t *o);
void onvif_event_caps(xml_out_t *o);

static void GetServices(soap_t *s)
{
    char want[8] = "";
    xml_child_text(s->body, "IncludeCapability", want, sizeof(want));
    const bool caps = !strcmp(want, "true") || !strcmp(want, "1");
    static const struct { const char *ns, *path; void (*caps)(xml_out_t *); int major, minor; } S[] = {
        {NS_DEVICE, "device_service", device_caps, 2, 60}, {NS_MEDIA, "media_service", onvif_media_caps, 2, 60},
        {NS_EVENTS, "event_service", onvif_event_caps, 2, 60}};
    xml_raw(s->out, "<tds:GetServicesResponse>");
    for (int i = 0; i < 3; i++) {
        xml_printf(s->out, "<tds:Service><tds:Namespace>%s</tds:Namespace><tds:XAddr>http://%s/onvif/%s</tds:XAddr>", S[i].ns, s->ip, S[i].path);
        if (caps) {
            xml_raw(s->out, "<tds:Capabilities>");
            S[i].caps(s->out);
            xml_raw(s->out, "</tds:Capabilities>");
        }
        xml_printf(s->out, "<tds:Version><tt:Major>%d</tt:Major><tt:Minor>%d</tt:Minor></tds:Version></tds:Service>", S[i].major, S[i].minor);
    }
    xml_raw(s->out, "</tds:GetServicesResponse>");
}

static void GetServiceCapabilities(soap_t *s)
{
    xml_raw(s->out, "<tds:GetServiceCapabilitiesResponse>");
    device_caps(s->out);
    xml_raw(s->out, "</tds:GetServiceCapabilitiesResponse>");
}

static void GetCapabilities(soap_t *s)
{
    bool device = false, events = false, media = false, any = false;
    xml_node_t n;
    for (bool ok = xml_first(s->body, &n); ok; ok = xml_next(s->body, &n)) {
        char c[16];
        if (!xml_is(&n, "Category") || !xml_text(&n, c, sizeof(c))) continue;
        any = true;
        const bool all = !strcmp(c, "All");
        if (all || !strcmp(c, "Device")) device = true;
        if (all || !strcmp(c, "Events")) events = true;
        if (all || !strcmp(c, "Media")) media = true;
    }
    if (!any) device = events = media = true;
    if (!device && !events && !media) {
        soap_fault(s, "s:Receiver", "ter:ActionNotSupported", "ter:NoSuchService", "No such service");
        return;
    }
    xml_raw(s->out, "<tds:GetCapabilitiesResponse><tds:Capabilities>");
    if (device)
        xml_printf(s->out,
                   "<tt:Device><tt:XAddr>http://%s/onvif/device_service</tt:XAddr><tt:Network><tt:IPFilter>false</tt:IPFilter>"
                   "<tt:ZeroConfiguration>false</tt:ZeroConfiguration><tt:IPVersion6>false</tt:IPVersion6><tt:DynDNS>false</tt:DynDNS></tt:Network>"
                   "<tt:System><tt:DiscoveryResolve>true</tt:DiscoveryResolve><tt:DiscoveryBye>true</tt:DiscoveryBye>"
                   "<tt:RemoteDiscovery>false</tt:RemoteDiscovery><tt:SystemBackup>false</tt:SystemBackup><tt:SystemLogging>false</tt:SystemLogging>"
                   "<tt:FirmwareUpgrade>false</tt:FirmwareUpgrade><tt:SupportedVersions><tt:Major>2</tt:Major><tt:Minor>60</tt:Minor>"
                   "</tt:SupportedVersions></tt:System><tt:IO><tt:InputConnectors>%d</tt:InputConnectors><tt:RelayOutputs>0</tt:RelayOutputs></tt:IO>"
                   "<tt:Security><tt:TLS1.1>false</tt:TLS1.1><tt:TLS1.2>false</tt:TLS1.2><tt:OnboardKeyGeneration>false</tt:OnboardKeyGeneration>"
                   "<tt:AccessPolicyConfig>false</tt:AccessPolicyConfig><tt:X.509Token>false</tt:X.509Token><tt:SAMLToken>false</tt:SAMLToken>"
                   "<tt:KerberosToken>false</tt:KerberosToken><tt:RELToken>false</tt:RELToken></tt:Security></tt:Device>", s->ip, ONVIF_DIGITAL_INPUTS);
    if (events)
        xml_printf(s->out,
                   "<tt:Events><tt:XAddr>http://%s/onvif/event_service</tt:XAddr><tt:WSSubscriptionPolicySupport>false</tt:WSSubscriptionPolicySupport>"
                   "<tt:WSPullPointSupport>true</tt:WSPullPointSupport><tt:WSPausableSubscriptionManagerInterfaceSupport>false"
                   "</tt:WSPausableSubscriptionManagerInterfaceSupport></tt:Events>", s->ip);
    if (media)
        xml_printf(s->out,
                   "<tt:Media><tt:XAddr>http://%s/onvif/media_service</tt:XAddr><tt:StreamingCapabilities><tt:RTPMulticast>false</tt:RTPMulticast>"
                   "<tt:RTP_TCP>false</tt:RTP_TCP><tt:RTP_RTSP_TCP>true</tt:RTP_RTSP_TCP></tt:StreamingCapabilities><tt:Extension>"
                   "<tt:ProfileCapabilities><tt:MaximumNumberOfProfiles>2</tt:MaximumNumberOfProfiles></tt:ProfileCapabilities></tt:Extension></tt:Media>",
                   s->ip);
    xml_raw(s->out, "</tds:Capabilities></tds:GetCapabilitiesResponse>");
}

static void GetDeviceInformation(soap_t *s)
{
    xml_printf(s->out,
               "<tds:GetDeviceInformationResponse><tds:Manufacturer>onvif-camera-esp32</tds:Manufacturer><tds:Model>ESP32-P4 USB Camera</tds:Model>"
               "<tds:FirmwareVersion>%s</tds:FirmwareVersion><tds:SerialNumber>%s</tds:SerialNumber><tds:HardwareId>ESP32-P4</tds:HardwareId>"
               "</tds:GetDeviceInformationResponse>", esp_app_get_description()->version, app_config_serial());
}

static void GetSystemDateAndTime(soap_t *s)
{
    const time_t t = time(NULL);
    struct tm tm;
    gmtime_r(&t, &tm);
    xml_printf(s->out,
               "<tds:GetSystemDateAndTimeResponse><tds:SystemDateAndTime><tt:DateTimeType>NTP</tt:DateTimeType>"
               "<tt:DaylightSavings>false</tt:DaylightSavings><tt:TimeZone><tt:TZ>UTC0</tt:TZ></tt:TimeZone><tt:UTCDateTime><tt:Time>"
               "<tt:Hour>%d</tt:Hour><tt:Minute>%d</tt:Minute><tt:Second>%d</tt:Second></tt:Time><tt:Date><tt:Year>%d</tt:Year>"
               "<tt:Month>%d</tt:Month><tt:Day>%d</tt:Day></tt:Date></tt:UTCDateTime></tds:SystemDateAndTime></tds:GetSystemDateAndTimeResponse>",
               tm.tm_hour, tm.tm_min, tm.tm_sec, tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
}

static void SetSystemDateAndTime(soap_t *s)
{
    char type[12] = "", v[6][8];
    static const char *const P[] = {"Date/Year", "Date/Month", "Date/Day", "Time/Hour", "Time/Minute", "Time/Second"};
    xml_child_text(s->body, "DateTimeType", type, sizeof(type));
    if (!strcmp(type, "Manual")) {
        xml_node_t u;
        if (!xml_child(s->body, "UTCDateTime", &u)) {
            FAULT_SENDER(s, "ter:InvalidDateTime", "UTCDateTime is missing");
            return;
        }
        int n[6];
        for (int i = 0; i < 6; i++) n[i] = xml_child_text(&u, P[i], v[i], sizeof(v[i])) ? atoi(v[i]) : -1;
        if (n[0] < 2024 || n[0] > 2099 || n[1] < 1 || n[1] > 12 || n[2] < 1 || n[2] > 31 || n[3] < 0 || n[3] > 23 || n[4] < 0 ||
            n[4] > 59 || n[5] < 0 || n[5] > 60) {
            FAULT_SENDER(s, "ter:InvalidDateTime", "Invalid date or time");
            return;
        }
        // SNTP knows better once it has an answer; this serves networks without a time server.
        network_status_t st;
        network_manager_get_status(&st);
        struct tm tm = {.tm_year = n[0] - 1900, .tm_mon = n[1] - 1, .tm_mday = n[2], .tm_hour = n[3], .tm_min = n[4], .tm_sec = n[5]};
        if (!st.time_synced) network_manager_set_time(mktime(&tm)); // the time zone is UTC
    } else if (strcmp(type, "NTP")) {
        FAULT_SENDER(s, "ter:InvalidDateTime", "Unknown DateTimeType");
        return;
    }
    xml_raw(s->out, "<tds:SetSystemDateAndTimeResponse/>");
}

static void GetNetworkInterfaces(soap_t *s)
{
    esp_netif_t *n[3];
    network_status_t st;
    network_manager_get_status(&st);
    const int count = network_manager_active_netifs(n, 3);
    xml_raw(s->out, "<tds:GetNetworkInterfacesResponse>");
    for (int i = 0; i < count; i++) {
        esp_netif_ip_info_t ip = {0};
        uint8_t mac[6] = {0};
        char addr[16];
        esp_netif_get_ip_info(n[i], &ip);
        esp_netif_get_mac(n[i], mac);
        esp_ip4addr_ntoa(&ip.ip, addr, sizeof(addr));
        const char *name = !strcmp(addr, st.eth_ip) ? "eth0" : "wlan0";
        esp_netif_dhcp_status_t d;
        const bool dhcp = esp_netif_dhcpc_get_status(n[i], &d) == ESP_OK && d == ESP_NETIF_DHCP_STARTED;
        const char *tag = dhcp ? "FromDHCP" : "Manual";
        xml_printf(s->out,
                   "<tds:NetworkInterfaces token=\"%s\"><tt:Enabled>true</tt:Enabled><tt:Info><tt:Name>%s</tt:Name>"
                   "<tt:HwAddress>%02x:%02x:%02x:%02x:%02x:%02x</tt:HwAddress><tt:MTU>1500</tt:MTU></tt:Info><tt:IPv4><tt:Enabled>true</tt:Enabled>"
                   "<tt:Config><tt:%s><tt:Address>%s</tt:Address><tt:PrefixLength>%d</tt:PrefixLength></tt:%s><tt:DHCP>%s</tt:DHCP></tt:Config>"
                   "</tt:IPv4></tds:NetworkInterfaces>",
                   name, name, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], tag, addr, __builtin_popcount(ip.netmask.addr), tag,
                   dhcp ? "true" : "false");
    }
    xml_raw(s->out, "</tds:GetNetworkInterfacesResponse>");
}

static void GetHostname(soap_t *s)
{
    xml_printf(s->out, "<tds:GetHostnameResponse><tds:HostnameInformation><tt:FromDHCP>false</tt:FromDHCP><tt:Name>%s</tt:Name>"
                       "</tds:HostnameInformation></tds:GetHostnameResponse>", app_config_hostname());
}

static void GetDNS(soap_t *s)
{
    esp_netif_dns_info_t d;
    xml_printf(s->out, "<tds:GetDNSResponse><tds:DNSInformation><tt:FromDHCP>%s</tt:FromDHCP>", s->cfg.static_ip ? "false" : "true");
    if (esp_netif_get_dns_info(esp_netif_get_default_netif(), ESP_NETIF_DNS_MAIN, &d) == ESP_OK && d.ip.type == ESP_IPADDR_TYPE_V4) {
        const char *tag = s->cfg.static_ip ? "DNSManual" : "DNSFromDHCP";
        xml_printf(s->out, "<tt:%s><tt:Type>IPv4</tt:Type><tt:IPv4Address>" IPSTR "</tt:IPv4Address></tt:%s>", tag, IP2STR(&d.ip.u_addr.ip4), tag);
    }
    xml_raw(s->out, "</tds:DNSInformation></tds:GetDNSResponse>");
}

static void GetNTP(soap_t *s)
{
    xml_raw(s->out, "<tds:GetNTPResponse><tds:NTPInformation><tt:FromDHCP>false</tt:FromDHCP><tt:NTPManual><tt:Type>DNS</tt:Type><tt:DNSname>");
    xml_escaped(s->out, s->cfg.ntp_server);
    xml_raw(s->out, "</tt:DNSname></tt:NTPManual></tds:NTPInformation></tds:GetNTPResponse>");
}

static void GetNetworkProtocols(soap_t *s)
{
    xml_raw(s->out, "<tds:GetNetworkProtocolsResponse>"
                    "<tds:NetworkProtocols><tt:Name>HTTP</tt:Name><tt:Enabled>true</tt:Enabled><tt:Port>80</tt:Port></tds:NetworkProtocols>"
                    "<tds:NetworkProtocols><tt:Name>RTSP</tt:Name><tt:Enabled>true</tt:Enabled><tt:Port>554</tt:Port></tds:NetworkProtocols>"
                    "</tds:GetNetworkProtocolsResponse>");
}

static void GetNetworkDefaultGateway(soap_t *s)
{
    esp_netif_ip_info_t ip = {0};
    esp_netif_get_ip_info(esp_netif_get_default_netif(), &ip);
    xml_printf(s->out, "<tds:GetNetworkDefaultGatewayResponse><tds:NetworkGateway><tt:IPv4Address>" IPSTR "</tt:IPv4Address></tds:NetworkGateway>"
                       "</tds:GetNetworkDefaultGatewayResponse>", IP2STR(&ip.gw));
}

static void GetScopes(soap_t *s)
{
    char scopes[512], *save;
    onvif_server_scopes(scopes, sizeof(scopes));
    xml_raw(s->out, "<tds:GetScopesResponse>");
    for (char *p = strtok_r(scopes, " ", &save); p; p = strtok_r(NULL, " ", &save))
        xml_printf(s->out, "<tds:Scopes><tt:ScopeDef>Fixed</tt:ScopeDef><tt:ScopeItem>%s</tt:ScopeItem></tds:Scopes>", p);
    xml_raw(s->out, "</tds:GetScopesResponse>");
}

static void GetDiscoveryMode(soap_t *s)
{
    xml_raw(s->out, "<tds:GetDiscoveryModeResponse><tds:DiscoveryMode>Discoverable</tds:DiscoveryMode></tds:GetDiscoveryModeResponse>");
}

static void GetUsers(soap_t *s)
{
    xml_raw(s->out, "<tds:GetUsersResponse><tds:User><tt:Username>");
    xml_escaped(s->out, s->cfg.username);
    xml_raw(s->out, "</tt:Username><tt:UserLevel>Administrator</tt:UserLevel></tds:User></tds:GetUsersResponse>");
}

static void SystemReboot(soap_t *s)
{
    xml_raw(s->out, "<tds:SystemRebootResponse><tds:Message>Restarting</tds:Message></tds:SystemRebootResponse>");
    s->restart = true;
}

#define OP(n) {#n, n, false}
#define OPEN(n) {#n, n, true}
// The open ones are those the ONVIF access policy puts in the class PRE_AUTH.
const soap_entry_t ONVIF_DEVICE_OPS[] = {
    OPEN(GetServices), OPEN(GetServiceCapabilities), OPEN(GetCapabilities), OPEN(GetHostname), OPEN(GetSystemDateAndTime),
    OP(SetSystemDateAndTime), OP(GetDeviceInformation), OP(GetNetworkInterfaces), OP(GetDNS), OP(GetNTP), OP(GetNetworkProtocols),
    OP(GetNetworkDefaultGateway), OP(GetScopes), OP(GetDiscoveryMode), OP(GetUsers), OP(SystemReboot), {0}};
