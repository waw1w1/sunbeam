package main

import (
	"github.com/jeessy2/ddns-go/v6/config"
	"testing"
)

func TestResults(t *testing.T) {
	names := []string{"a.example.org"}
	check := func(ip string, records ...*config.Domain) int { return familyResult(true, names, ip, records) }
	ip := "2001:db8::1"
	if check("", &config.Domain{}) != noAddress || check(ip) != failed || check(ip, nil) != failed ||
		check(ip, &config.Domain{UpdateStatus: config.UpdatedFailed}) != failed ||
		check(ip, &config.Domain{}) != unchanged || check(ip, &config.Domain{UpdateStatus: config.UpdatedSuccess}) != updated ||
		combine(updated, failed) != failed || combine(noAddress, unchanged) != noAddress || combine(unchanged, updated) != updated {
		t.Fatal("incorrect outcome")
	}
}

func TestMissingAdapterAndUnsafeSource(t *testing.T) {
	g := config.DnsConfig{}
	g.DNS.Name = "huaweicloud"
	g.Ipv6.Enable = true
	g.Ipv6.GetType = "netInterface"
	g.Ipv6.NetInterface = "__sunbeam_missing_test_adapter__"
	g.Ipv6.Domains = []string{"probe.invalid"}
	if run([]config.DnsConfig{g}) != noAddress {
		t.Fatal("missing adapter reported success")
	}
	g.Ipv6.GetType = "cmd"
	if run([]config.DnsConfig{g}) != invalid || provider("callback") != nil || run(nil) != invalid {
		t.Fatal("unsafe worker input")
	}
}
