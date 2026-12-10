#include "net_sniffer.h"

#include <string.h>
#include <stdio.h>

#include "esp_log.h"
#include "lwip/inet.h"
#include "lwip/netif.h"
#include "lwip/prot/ip.h"
#include "lwip/prot/ip4.h"
#include "lwip/prot/tcp.h"
#include "lwip/prot/udp.h"
#include "lwip/tcpip.h"

static const char *TAG = "NET_SNIFFER";
static netif_input_fn s_original_sta_input;
static struct netif *s_sniffed_netif;
static net_sniffer_config_t s_config;
static bool s_started;

static void ipv4_to_string(uint32_t network_order_ip, char *out, size_t out_size)
{
    const uint32_t ip = lwip_ntohl(network_order_ip);
    (void)snprintf(out, out_size, "%u.%u.%u.%u",
                   (unsigned)((ip >> 24) & 0xFFU),
                   (unsigned)((ip >> 16) & 0xFFU),
                   (unsigned)((ip >> 8) & 0xFFU),
                   (unsigned)(ip & 0xFFU));
}

static err_t sniff_netif_input(struct pbuf *p, struct netif *inp)
{
    if (p && p->payload && p->len >= (u16_t)sizeof(struct ip_hdr)) {
        const struct ip_hdr *iph = (const struct ip_hdr *)p->payload;
        const u16_t ip_header_len = (u16_t)(IPH_HL(iph) * 4U);
        const u8_t protocol = IPH_PROTO(iph);
        char source_ip[16] = {0};
        ipv4_to_string(iph->src.addr, source_ip, sizeof(source_ip));

        if (protocol == IP_PROTO_UDP && s_config.log_udp &&
            ip_header_len >= sizeof(struct ip_hdr) &&
            p->len >= (u16_t)(ip_header_len + sizeof(struct udp_hdr))) {
            const struct udp_hdr *udph = (const struct udp_hdr *)
                ((const u8_t *)p->payload + ip_header_len);
            const uint16_t source_port = lwip_ntohs(udph->src);
            const uint16_t dest_port = lwip_ntohs(udph->dest);

            if (dest_port != s_config.udp_ignore_port_1 &&
                dest_port != s_config.udp_ignore_port_2) {
                ESP_LOGI(TAG, "[RX UDP] %s:%u -> :%u (%u B)",
                         source_ip, (unsigned)source_port, (unsigned)dest_port,
                         (unsigned)p->tot_len);
            }
        } else if (protocol == IP_PROTO_TCP && s_config.log_tcp &&
                   ip_header_len >= sizeof(struct ip_hdr) &&
                   p->len >= (u16_t)(ip_header_len + sizeof(struct tcp_hdr))) {
            const struct tcp_hdr *tcph = (const struct tcp_hdr *)
                ((const u8_t *)p->payload + ip_header_len);
            const uint16_t source_port = lwip_ntohs(tcph->src);
            const uint16_t dest_port = lwip_ntohs(tcph->dest);

            if (dest_port == s_config.tcp_detail_port) {
                ESP_LOGI(TAG, "[RX TCP :%u] %s:%u -> :%u (seq=%u, %u B)",
                         (unsigned)dest_port, source_ip, (unsigned)source_port,
                         (unsigned)dest_port, (unsigned)lwip_ntohl(tcph->seqno),
                         (unsigned)p->tot_len);
            } else {
                ESP_LOGI(TAG, "[RX TCP] %s:%u -> :%u (%u B)",
                         source_ip, (unsigned)source_port, (unsigned)dest_port,
                         (unsigned)p->tot_len);
            }
        }
    }

    if (s_original_sta_input) return s_original_sta_input(p, inp);
    return tcpip_input(p, inp);
}

esp_err_t net_sniffer_start(const net_sniffer_config_t *config)
{
    if (s_started) return ESP_OK;

    s_config.log_udp = NET_SNIFFER_LOG_UDP != 0;
    s_config.log_tcp = NET_SNIFFER_LOG_TCP != 0;
    s_config.udp_ignore_port_1 = NET_SNIFFER_UDP_IGNORE_PORT_1;
    s_config.udp_ignore_port_2 = NET_SNIFFER_UDP_IGNORE_PORT_2;
    s_config.tcp_detail_port = NET_SNIFFER_TCP_DETAIL_PORT;

    if (config) s_config = *config;

    for (struct netif *netif = netif_list; netif; netif = netif->next) {
        if (netif->name[0] == 's' && netif->name[1] == 't') {
            s_original_sta_input = netif->input;
            s_sniffed_netif = netif;
            netif->input = sniff_netif_input;
            s_started = true;
            ESP_LOGI(TAG, "Сніфер активовано на STA %c%c",
                     netif->name[0], netif->name[1]);
            return ESP_OK;
        }
    }

    ESP_LOGW(TAG, "STA netif ще не знайдений; сніфер не встановлено");
    return ESP_ERR_NOT_FOUND;
}

esp_err_t net_sniffer_stop(void)
{
    if (!s_started || !s_sniffed_netif) return ESP_OK;

    if (s_sniffed_netif->input == sniff_netif_input) {
        s_sniffed_netif->input = s_original_sta_input;
    }

    s_original_sta_input = NULL;
    s_sniffed_netif = NULL;
    s_started = false;
    ESP_LOGI(TAG, "Сніфер вимкнено");
    return ESP_OK;
}
