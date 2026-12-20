#include "stdafx.h"
#include "rpcn_config.h"
#include "Utilities/File.h"

cfg_rpcn g_cfg_rpcn;

LOG_CHANNEL(rpcn_log, "rpcn");

void cfg_rpcn::load()
{
	const std::string path = cfg_rpcn::get_path();

	if (fs::file cfg_file(path, fs::read); cfg_file)
	{
		rpcn_log.notice("Loading RPCN config. Path: %s", path);
		from_string(cfg_file.to_string());
	}
	else
	{
		rpcn_log.notice("RPCN config missing. Using default settings. Path: %s", path);
		from_default();
	}

	// Update config from old version(s)
	if (version == 1)
	{
		password.from_string("");
		version.set(2);
		save();
	}

	// The active account is missing from the list if the config was last saved by a version without multiple accounts
	store_active_account();
}

void cfg_rpcn::save() const
{
#ifdef _WIN32
	const std::string path_to_cfg = fs::get_config_dir(true);
	if (!fs::create_path(path_to_cfg))
	{
		rpcn_log.error("Could not create path: %s", path_to_cfg);
	}
#endif

	const std::string path = cfg_rpcn::get_path();

	if (!cfg::node::save(path))
	{
		rpcn_log.error("Could not save config: %s (error=%s)", path, fs::g_tls_error);
	}
}

std::string cfg_rpcn::get_path()
{
	return fs::get_config_dir(true) + "rpcn.yml";
}

std::string cfg_rpcn::generate_npid()
{
	std::string gen_npid = "RPCS3_";

	const char list_chars[] = {'0', '1', '2', '3', '4', '5', '6', '7', '8', '9', 'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H', 'I', 'J', 'K', 'L', 'M', 'N', 'O', 'P', 'Q', 'R', 'S', 'T', 'U', 'V', 'W', 'X',
		'Y', 'Z', 'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 'k', 'l', 'm', 'n', 'o', 'p', 'q', 'r', 's', 't', 'u', 'v', 'w', 'x', 'y', 'z'};

	std::srand(static_cast<u32>(time(nullptr)));

	for (int i = 0; i < 10; i++)
	{
		gen_npid += list_chars[std::rand() % (sizeof(list_chars))];
	}

	return gen_npid;
}

std::string cfg_rpcn::get_host() const
{
	return host.to_string();
}

std::string cfg_rpcn::get_host_description()
{
	const std::string cur_host = get_host();

	for (const auto& [desc, host] : get_hosts())
	{
		if (host == cur_host)
		{
			return desc;
		}
	}

	return "Unknown";
}

std::vector<std::pair<std::string, std::string>> cfg_rpcn::get_hosts()
{
	std::vector<std::pair<std::string, std::string>> vec_hosts;
	const std::string host_str = hosts.to_string();
	const auto hosts_list = fmt::split_sv(host_str, {"|||"});

	for (const auto& cur_host : hosts_list)
	{
		auto desc_and_host = fmt::split(cur_host, {"|"});
		if (desc_and_host.size() != 2)
		{
			rpcn_log.error("Invalid host in the list of hosts: %s", cur_host);
			continue;
		}
		vec_hosts.push_back(std::make_pair(std::move(desc_and_host[0]), std::move(desc_and_host[1])));
	}

	if (vec_hosts.empty())
	{
		hosts.from_default();
		save();
		return get_hosts();
	}

	return vec_hosts;
}

std::vector<std::string> cfg_rpcn::get_accounts() const
{
	std::vector<std::string> npids;
	const std::string cur_host = get_host();

	for (account& acc : load_accounts())
	{
		if (acc.host == cur_host)
		{
			npids.push_back(std::move(acc.npid));
		}
	}

	std::sort(npids.begin(), npids.end());

	return npids;
}

bool cfg_rpcn::has_account(std::string_view npid) const
{
	const auto npids = get_accounts();
	return std::find(npids.begin(), npids.end(), npid) != npids.end();
}

std::string cfg_rpcn::get_npid()
{
	std::string final_npid = npid.to_string();
	if (final_npid.empty())
	{
		final_npid = cfg_rpcn::generate_npid();
		save();
	}

	return final_npid;
}

std::string cfg_rpcn::get_password() const
{
	return password.to_string();
}

std::string cfg_rpcn::get_token() const
{
	return token.to_string();
}

bool cfg_rpcn::get_ipv6_support() const
{
	return ipv6_support.get();
}

void cfg_rpcn::set_host(std::string_view host)
{
	if (get_host() == host)
	{
		return;
	}

	this->host.from_string(host);
	select_last_used_account();
}

void cfg_rpcn::set_npid(std::string_view npid)
{
	erase_account(this->npid.to_string());
	this->npid.from_string(npid);
	store_active_account();
}

void cfg_rpcn::set_password(std::string_view password)
{
	this->password.from_string(password);
	store_active_account();
}

void cfg_rpcn::set_password(std::string_view npid, std::string_view password)
{
	if (this->npid.to_string() == npid)
	{
		set_password(password);
		return;
	}

	const std::string cur_host = get_host();
	auto vec_accounts = load_accounts();

	for (account& acc : vec_accounts)
	{
		if (acc.host == cur_host && acc.npid == npid)
		{
			acc.password = password;
		}
	}

	store_accounts(vec_accounts);
}

void cfg_rpcn::set_token(std::string_view token)
{
	this->token.from_string(token);
	store_active_account();
}

void cfg_rpcn::set_ipv6_support(bool ipv6_support)
{
	this->ipv6_support.set(ipv6_support);
}

void cfg_rpcn::set_hosts(const std::vector<std::pair<std::string, std::string>>& vec_hosts)
{
	std::string final_string;
	for (const auto& [cur_desc, cur_host] : vec_hosts)
	{
		fmt::append(final_string, "%s|%s|||", cur_desc, cur_host);
	}

	if (final_string.empty())
	{
		hosts.from_default();
		return;
	}

	final_string.resize(final_string.size() - 3);
	hosts.from_string(final_string);
}

bool cfg_rpcn::add_host(std::string_view new_description, std::string_view new_host)
{
	auto cur_hosts = get_hosts();

	for (const auto& [cur_desc, cur_host] : cur_hosts)
	{
		if (cur_desc == new_description && cur_host == new_host)
			return false;
	}

	cur_hosts.push_back(std::make_pair(std::string(new_description), std::string(new_host)));
	set_hosts(cur_hosts);

	return true;
}

bool cfg_rpcn::is_official_host(std::string_view description, std::string_view host)
{
	return description == "Official RPCN Server" && host == "np.rpcs3.net";
}

bool cfg_rpcn::remove_host(std::string_view description, std::string_view host)
{
	// Do not remove default server
	if (is_official_host(description, host))
	{
		return true;
	}

	auto cur_hosts = get_hosts();

	for (auto it = cur_hosts.begin(); it != cur_hosts.end(); it++)
	{
		if (it->first == description && it->second == host)
		{
			cur_hosts.erase(it);
			set_hosts(cur_hosts);
			erase_orphan_accounts();
			return true;
		}
	}

	return false;
}

void cfg_rpcn::add_account(std::string_view npid, std::string_view password, std::string_view token)
{
	this->npid.from_string(npid);
	this->password.from_string(password);
	this->token.from_string(token);
	store_active_account();
}

bool cfg_rpcn::select_account(std::string_view npid)
{
	const std::string cur_host = get_host();

	for (const account& acc : load_accounts())
	{
		if (acc.host == cur_host && acc.npid == npid)
		{
			add_account(acc.npid, acc.password, acc.token);
			return true;
		}
	}

	return false;
}

void cfg_rpcn::remove_account(std::string_view npid)
{
	erase_account(npid);

	if (this->npid.to_string() == npid)
	{
		select_last_used_account();
	}
}

std::vector<cfg_rpcn::account> cfg_rpcn::load_accounts() const
{
	std::vector<account> vec_accounts;

	for (const std::string& cur_account : fmt::split(accounts.to_string(), {"|||"}))
	{
		// Password and token can be empty
		auto fields = fmt::split(cur_account, {","}, false);
		if (fields.size() != 4 || fields[0].empty())
		{
			// Do not log the content, it can hold credentials
			rpcn_log.error("Invalid account in the list of accounts");
			continue;
		}

		vec_accounts.push_back({std::move(fields[0]), std::move(fields[1]), std::move(fields[2]), std::move(fields[3])});
	}

	return vec_accounts;
}

void cfg_rpcn::store_accounts(const std::vector<account>& vec_accounts)
{
	std::string final_string;
	for (const account& acc : vec_accounts)
	{
		fmt::append(final_string, "%s%s,%s,%s,%s", final_string.empty() ? "" : "|||", acc.npid, acc.password, acc.token, acc.host);
	}

	accounts.from_string(final_string);
}

void cfg_rpcn::erase_account(std::string_view npid)
{
	const std::string cur_host = get_host();

	auto vec_accounts = load_accounts();
	std::erase_if(vec_accounts, [&](const account& acc) { return acc.host == cur_host && acc.npid == npid; });
	store_accounts(vec_accounts);
}

void cfg_rpcn::erase_orphan_accounts()
{
	const auto cur_hosts = get_hosts();
	const auto is_orphan = [&](std::string_view host)
	{
		return std::none_of(cur_hosts.begin(), cur_hosts.end(), [&](const auto& cur_host) { return cur_host.second == host; });
	};

	auto vec_accounts = load_accounts();
	std::erase_if(vec_accounts, [&](const account& acc) { return is_orphan(acc.host); });
	store_accounts(vec_accounts);

	if (is_orphan(get_host()))
	{
		select_last_used_account();
	}
}

void cfg_rpcn::store_active_account()
{
	account active{npid.to_string(), password.to_string(), token.to_string(), get_host()};

	if (active.npid.empty() || active.host.empty())
	{
		return;
	}

	// Update the list in a single step, other threads can load the config at the same time
	auto vec_accounts = load_accounts();
	std::erase_if(vec_accounts, [&](const account& acc) { return acc.host == active.host && acc.npid == active.npid; });
	vec_accounts.insert(vec_accounts.begin(), std::move(active));
	store_accounts(vec_accounts);
}

void cfg_rpcn::select_last_used_account()
{
	const std::string cur_host = get_host();

	for (const account& acc : load_accounts())
	{
		if (acc.host == cur_host)
		{
			add_account(acc.npid, acc.password, acc.token);
			return;
		}
	}

	// No account for this host
	npid.from_string("");
	password.from_string("");
	token.from_string("");
}

std::optional<std::pair<std::string, u16>> parse_rpcn_host(std::string_view host)
{
	if (host.empty())
	{
		rpcn_log.error("RPCN host is empty!");
		return std::nullopt;
	}

	auto splithost = fmt::split(host, {":"});
	if (splithost.size() != 1 && splithost.size() != 2)
	{
		rpcn_log.error("RPCN host is invalid!");
		return std::nullopt;
	}

	u16 port = 31313;

	if (splithost.size() == 2)
	{
		port = ::narrow<u16>(std::stoul(splithost[1]));
		if (port == 0)
		{
			rpcn_log.error("RPCN port is invalid!");
			return std::nullopt;
		}
	}

	return std::make_pair(std::move(splithost[0]), port);
}
