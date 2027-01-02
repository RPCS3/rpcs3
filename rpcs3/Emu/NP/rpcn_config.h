#pragma once

#include "Utilities/Config.h"

struct cfg_rpcn : cfg::node
{
	cfg::uint32 version{this, "Version", 2};
	cfg::string host{this, "Host", "np.rpcs3.net"};
	cfg::string npid{this, "NPID", ""};
	cfg::string password{this, "Password", ""};
	cfg::string token{this, "Token", ""};
	cfg::string hosts{this, "Hosts", "Official RPCN Server|np.rpcs3.net"};
	cfg::string accounts{this, "Accounts", ""}; // Accounts of all the servers, the last used ones first. Host, NPID, Password and Token hold the active one
	cfg::_bool ipv6_support{this, "Experimental IPv6 support", false};

	void load();
	void save() const;

	std::string get_host() const;
	std::string get_host_description(); // not const because of get_hosts
	std::string get_npid(); // not const because it can save if npid is requested and it has never been set
	std::string get_password() const;
	std::string get_token() const;
	bool get_ipv6_support() const;
	std::vector<std::pair<std::string, std::string>> get_hosts(); // saves default if no valid server in the list
	std::vector<std::string> get_accounts() const; // sorted npids of the accounts of the current host
	bool has_account(std::string_view npid) const; // checks the accounts of the current host

	void set_host(std::string_view host); // also activates the last used account of the host
	void set_npid(std::string_view npid); // renames the active account
	void set_password(std::string_view password);
	void set_password(std::string_view npid, std::string_view password); // for any account of the current host
	void set_token(std::string_view token);
	void set_ipv6_support(bool ipv6_support);
	bool add_host(std::string_view description, std::string_view host);
	static bool is_official_host(std::string_view description, std::string_view host);
	bool remove_host(std::string_view description, std::string_view host); // also removes the accounts of the host
	void add_account(std::string_view npid, std::string_view password, std::string_view token); // also activates the account
	bool select_account(std::string_view npid);
	void remove_account(std::string_view npid);

private:
	struct account
	{
		std::string npid;
		std::string password;
		std::string token;
		std::string host;
	};

	static std::string get_path();
	static std::string generate_npid();
	void set_hosts(const std::vector<std::pair<std::string, std::string>>& vec_hosts);
	std::vector<account> load_accounts() const;
	void store_accounts(const std::vector<account>& vec_accounts);
	void erase_account(std::string_view npid);
	void erase_orphan_accounts();
	void store_active_account();
	void select_last_used_account();
};

std::optional<std::pair<std::string, u16>> parse_rpcn_host(std::string_view host);

extern cfg_rpcn g_cfg_rpcn;
