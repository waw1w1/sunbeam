// Command ddns-once runs the upstream providers once, without a web server or timer.
// Exit status is the only IPC result. No cloud responses or credentials are logged.
package main

import (
	"encoding/json"
	"io"
	"log"
	"net"
	"os"

	"github.com/jeessy2/ddns-go/v6/config"
	"github.com/jeessy2/ddns-go/v6/dns"
	"github.com/jeessy2/ddns-go/v6/util"
)

// These values form the worker protocol with src/platform/windows/ddns.cpp.
const (
	updated   = 0
	unchanged = 10
	noAddress = 11
	failed    = 12
	invalid   = 13
)

// provider uses the same implementations as dns.RunOnce. Its wrapper discards
// the per-record outcomes, so call the underlying public interface directly.
func provider(name string) dns.DNS {
	switch name {
	case "alidns":
		return &dns.Alidns{}
	case "aliesa":
		return &dns.Aliesa{}
	case "tencentcloud":
		return &dns.TencentCloud{}
	case "trafficroute":
		return &dns.TrafficRoute{}
	case "dnspod":
		return &dns.Dnspod{}
	case "dnsla":
		return &dns.Dnsla{}
	case "cloudflare":
		return &dns.Cloudflare{}
	case "huaweicloud":
		return &dns.Huaweicloud{}
	case "baiducloud":
		return &dns.BaiduCloud{}
	case "porkbun":
		return &dns.Porkbun{}
	case "godaddy":
		return &dns.GoDaddyDNS{}
	case "namecheap":
		return &dns.NameCheap{}
	case "namesilo":
		return &dns.NameSilo{}
	case "vercel":
		return &dns.Vercel{}
	case "dynadot":
		return &dns.Dynadot{}
	case "dynv6":
		return &dns.Dynv6{}
	case "spaceship":
		return &dns.Spaceship{}
	case "nowcn":
		return &dns.Nowcn{}
	case "eranet":
		return &dns.Eranet{}
	case "tnethk":
		return &dns.Tnethk{}
	case "gcore":
		return &dns.Gcore{}
	case "edgeone":
		return &dns.EdgeOne{}
	case "nsone":
		return &dns.NSOne{}
	case "name_com":
		return &dns.NameCom{}
	case "rainyun":
		return &dns.Rainyun{}
	case "cloudns":
		return &dns.ClouDNS{}
	case "desec":
		return &dns.DeSEC{}
	}
	return nil
}

// familyResult also checks missing addresses and dropped domains. Upstream
// normally waits for three failures before marking a missing IP as failed.
func familyResult(enabled bool, names []string, address string, records []*config.Domain) int {
	if !enabled {
		return unchanged
	}
	if net.ParseIP(address) == nil {
		return noAddress
	}
	if len(names) == 0 || len(records) != len(names) {
		return failed
	}
	result := unchanged
	for _, record := range records {
		if record == nil {
			return failed
		}
		switch record.UpdateStatus {
		case config.UpdatedSuccess:
			result = updated
		case "", config.UpdatedNothing: // Provider found the same address.
		default:
			return failed
		}
	}
	return result
}

// combine preserves failure even if another record was updated successfully.
func combine(a, b int) int {
	if a > unchanged || b > unchanged {
		return max(a, b)
	}
	return min(a, b)
}

// run processes every profile without allowing a command or URL as an IP source.
func run(groups []config.DnsConfig) int {
	if len(groups) == 0 {
		return invalid
	}
	result := unchanged
	for i := range groups {
		g := &groups[i]
		p := provider(g.DNS.Name)
		if p == nil || (!g.Ipv4.Enable && !g.Ipv6.Enable) ||
			(g.Ipv4.Enable && g.Ipv4.GetType != "netInterface") ||
			(g.Ipv6.Enable && g.Ipv6.GetType != "netInterface") {
			return invalid
		}
		p.Init(g, &util.IpCache{}, &util.IpCache{})
		d := p.AddUpdateDomainRecords()
		result = combine(result, familyResult(g.Ipv4.Enable, g.Ipv4.Domains, d.Ipv4Addr, d.Ipv4Domains))
		result = combine(result, familyResult(g.Ipv6.Enable, g.Ipv6.Domains, d.Ipv6Addr, d.Ipv6Domains))
	}
	return result
}

func main() {
	log.SetOutput(io.Discard)
	var input struct {
		DnsConf  []config.DnsConfig
		Resolver string
	}
	if err := json.NewDecoder(os.Stdin).Decode(&input); err != nil {
		os.Exit(invalid)
	}
	if input.Resolver != "" {
		if net.ParseIP(input.Resolver) == nil {
			os.Exit(invalid)
		}
		util.SetDNS(input.Resolver)
	}
	util.InitBackupDNS(input.Resolver, "zh")
	os.Exit(run(input.DnsConf))
}
