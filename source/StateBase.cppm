// Copyright (c) 2026, Fuze.page
// Fuze Human-oriented License v1
module;
#include <boost/asio.hpp>
#include <boost/json/object.hpp>
#include <boost/json/serialize.hpp>
#include <filesystem>
#include <iostream>
#include <list>
#include <print>
#include <sodium.h>
#include <unordered_set>
export module FuzeHttp.State;
import FuzeDBI;
import FuzeHttp.Core;
import FuzeHttp.Migrations;
import FuzeHttp.PermissionObject;
import FuzeHttp.Request;
import FuzeHttp.Secret;
import FuzeHttp.Utils;

export namespace FuzeHttp {
class StateBase : public PermissionManager {
public:
	StateBase(FuzeDBI::Connection* db) : PermissionManager(0, db), db(db) {
		this->loadSessions();
		this->loadClients();
		// Link accounts to clients
		for (const auto& client_pair : this->clients) {
			if (client_pair.second.account_id) {
				int account_id = client_pair.second.account_id.value();
				auto it = this->accounts.find(account_id);
				if (it == this->accounts.end())
					throw std::runtime_error(std::format("Client {} refers to account {} which does not exist", client_pair.first, account_id));
				it->second.client_id = client_pair.first;
				std::cout << "Account " <<account_id << " = Client " <<client_pair.first << std::endl;
			}
		}
	}
	virtual void start() {} // called after options set
	virtual void addMigrations() {}
	std::optional<Client> getClientIfExists(FuzeHttp::_Request::MessageType& message) const {
		auto cookie_header = message.find("Cookie");
		if (cookie_header == message.end())
			return {};
		std::string cookie = cookie_header->value();
		std::string session_id_base64 = cookie.substr(cookie.find("=")+1);
		// TODO trim if multiple cookies found
		std::cout << "[FuzeHttp] Received session ID: '" <<session_id_base64 << "'" << std::endl;
		std::lock_guard<std::mutex> lock(mutex);
		if (std::unordered_map<std::string, FuzeHttp::Session>::const_iterator it = this->sessions.find(session_id_base64); it != this->sessions.end()) {
			auto client_it = this->clients.find(it->second.client_id);
			if (client_it == this->clients.end()) {
				std::print(std::cerr, "[FuzeHttp] Session ID linked to client with id {} which does not exist", it->second.client_id);
				return {};
			}
			else {
				std::println("Client ID: {}", client_it->second.id);
				if (client_it->second.account_id)
					std::println("----Account ID: {}", client_it->second.account_id.value());
				return client_it->second;
			}
		}
		else
			return {};
	}
	Client createClient(std::optional<int> account_id = {}) {
		int new_client_id = db->incrementSequence("client_id");
		std::println("[FuzeHttp] Creating new client with ID {}...", new_client_id);
		std::lock_guard<std::mutex> lock(mutex);
		if (account_id) {
			db->query<void>("INSERT INTO client(id, account_id) VALUES ($1, $2)", new_client_id, account_id.value());
			this->accounts.at(account_id.value()).client_id = new_client_id;
		}
		else
			db->query<void>("INSERT INTO client(id) VALUES ($1)", new_client_id);
		Client client{.id = new_client_id, .account_id = account_id};
		this->clients.emplace(new_client_id, client);
		std::println("done.");
		return client;
	}
	// std::variant<Client, FuzeHttp::Response> getRequiredClient(FuzeHttp::Request req) const;
	std::string createSession(int client_id) {
		std::println("[FuzeHttp] Creating new session for client {}...", client_id);
		std::lock_guard<std::mutex> lock(mutex);
		FuzeHttp::Session session{
			.client_id = client_id,
			.created_at = std::chrono::system_clock::now()
		};
		std::string key_base64 = generateKeyBase64(this->sessions);
		db->query<void>("INSERT INTO session(client_id, key, created_at) VALUES ($1, $2, $3)", client_id, key_base64, (int)std::chrono::duration_cast<std::chrono::seconds>(session.created_at.time_since_epoch()).count());
		// db->createSession(
		// 	key_base64,
		// 	session.client_id,
		// 	std::chrono::duration_cast<std::chrono::minutes>(session.created_at.time_since_epoch()).count()
		// );
		this->sessions.emplace(key_base64, std::move(session));
		std::println("done.");
		return key_base64;
	}
	std::string createInvite(int granted_group_id) {
		std::lock_guard<std::mutex> lock(mutex);
		FuzeHttp::Invite invite{
			.granted_group_id = granted_group_id,
			.created_at = std::chrono::system_clock::now()
		};
		std::string key_base64 = FuzeHttp::generateKeyBase64(this->sessions);
		// TODO save invite to database
		std::cout << "[shared_state] Created invite with key " << key_base64 << std::endl;
		this->invites.emplace(key_base64, std::move(invite));
		return key_base64;
	}
	int getGrantedGroupIdFromInvite(const std::string& invite_key_base64) const { // returns PUBLIC if none found
		std::lock_guard<std::mutex> lock(mutex);
		if (std::unordered_map<std::string, FuzeHttp::Invite>::const_iterator invite = this->invites.find(invite_key_base64); invite != this->invites.end())
			return invite->second.granted_group_id;
		else
			return static_cast<int>(BUILTIN_GROUPS::PUBLIC);
	}
	void clearExpiredSessions() {
		std::lock_guard<std::mutex> lock(mutex);
		int initial_number_of_sessions = this->sessions.size();
		std::chrono::time_point<std::chrono::system_clock> current_time = std::chrono::system_clock::now();
		std::erase_if(this->sessions, [this, &current_time](const std::pair<std::string, FuzeHttp::Session>& session_pair){
			if (session_pair.second.created_at + this->authorization_token_lifespan < current_time) {
				db->query<void>("DELETE FROM session WHERE key = $1", session_pair.first);
				return true;
			}
			else
				return false;
		});
		std::cout << "[shared_state] Cleared " << initial_number_of_sessions - this->sessions.size() << " expired sessions." << std::endl;
	}
	const std::filesystem::path& getDocumentRoot() const { return document_root; }
	const std::filesystem::path& getDocumentCacheRoot() const { return document_cache_root; }
	const Secret* secret() const { return unique_secret.get(); }
	// void websocketJoin (FuzeHttp::WebsocketSession* session) {
	// 	std::lock_guard<std::mutex> lock(mutex);
	// 	websocket_sessions.insert(session);
	// }
	// virtual void websocketRead (FuzeHttp::WebsocketSession* session) {}
	// void websocketLeave(FuzeHttp::WebsocketSession* session) {
	// 	std::lock_guard<std::mutex> lock(mutex);
	// 	websocket_sessions.erase(session);
	// }
	void setSecretFromEnvironmentVariable(const std::string& environment_variable_for_secret, bool secret_required) {
		std::print("Getting secret... ");
		std::lock_guard<std::mutex> lock(mutex);
		if (const char* secret_pointer = std::getenv(environment_variable_for_secret.c_str())) {
			this->unique_secret = std::make_unique<FuzeHttp::Secret>(secret_pointer);
			std::println("Saved.");
		}
		else if (secret_required)
			throw std::runtime_error(std::format("Environment variable {} not found. Specify `environment_variable_for_secret` OR set secret_required=false", environment_variable_for_secret));
		else
			std::println("Warning: Environment variable {} not found. Continuing anyway because secret_required is set to false.", environment_variable_for_secret);
	}
	std::string getIntermediateSaltFromAccount(int account_id) const {
		return db->query<std::string>("SELECT intermediate_salt_base64 FROM account WHERE id = $1", account_id);
	}
	const FuzeHttp::Client getClientFromAccountId(int account_id) const { // We assume the account with the ID is already checked
		std::lock_guard<std::mutex> lock(mutex);
		if (!this->accounts.at(account_id).client_id)
			throw std::runtime_error(std::format("[getClientFromAccountId] No client ID assigned to account {}", account_id));
		int client_id = this->accounts.at(account_id).client_id.value();
		auto it = this->clients.find(client_id);
		if (it == this->clients.end())
			throw std::runtime_error(std::format("Account {} refers to Client {} which does not exist", account_id, client_id));
		std::println("From account {} found client {}", account_id, it->second.id);
		return it->second;
	}
	void makeMigrationsIfNeeded(const std::optional<std::string> database_version) {
		std::println("Server version:   \t{}", server_version);
		if (database_version) {
			std::println("Database version: \t{}", database_version.value());
			if (database_version.value() > server_version)
				throw std::format("Error: database version {} is newer than server version {}", database_version.value(), server_version);
			// std::println("Database version: {}", database_version.value());
			// Migrations::makeMigrations(this->db, database_version.value(), current_version);
			this->migrations.makeNewMigrations(db, database_version.value(), server_version);
		}
		else
			std::println("Database version: \tNot applicable (database newly created)");
	}
	// const std::unordered_map<std::string, std::string> busted_target_to_target;
	// const std::unordered_set<std::string> files_generated_from_templates;
	// virtual void start() {};
	// FuzeHttp::Server* server;
	FuzeDBI::Connection* db;
	std::string server_version;
	std::filesystem::path program_location;
	std::filesystem::path document_root;
	std::filesystem::path document_cache_root;
	std::filesystem::path media_location;
	std::unordered_map<std::string /*target*/, std::string /*etag*/> manifest_frontend_etags;
	std::unordered_map<std::string, std::string> busted_target_to_target;
	std::unordered_set<std::string> files_generated_from_templates;
	std::string frontend_etag; // Changes when any frontend file changes, ensuring client refreshes cache.
	unsigned int parser_body_size_limit_mb;
	boost::asio::io_context* io_context;
protected:
	const std::optional<Client> getClientFromSession(const std::string& session_id_base64) const {
		std::lock_guard<std::mutex> lock(mutex);
		if (std::unordered_map<std::string, FuzeHttp::Session>::const_iterator session = this->sessions.find(session_id_base64); session != this->sessions.end())
			return this->clients.at(session->second.client_id);
		else
			return {};
	}
	Migrations migrations;

	// void createOwnerAccount(DatabaseConnection* db, const std::string& username, const std::string& password);

	// std::variant<http::file_body::value_type, FuzeHttp::Response> openFile(std::filesystem::path path) const;


	// virtual void onWebsocketJoin  (WebsocketSession* session) {}
	// virtual void onWebsocketLeave (WebsocketSession* session) {}
	std::unordered_map<int, Client> clients;
	std::unordered_map<std::string /*key_base64*/, Session> sessions;
	std::unordered_map<std::string /*key_base64*/, Invite> invites;
	// std::unordered_map<int, std::unique_ptr<PermissionManagedObject>> permission_objects;
	// Keep a list of all the websocket-connected clients
	// std::unordered_set<FuzeHttp::WebsocketSession*> websocket_sessions;
	// std::unordered_map<std::filesystem::path, std::string> document_etags;
	// FuzeDBI::Connection* fuze_dbi;
	// std::vector<FuzeHttp::ProgramOptionBase*> options;
	// This mutex synchronizes all access to websocket_sessions
	mutable std::mutex mutex;
private:
	void loadSessions() {
		for (auto session_tuple : db->queryRows<std::tuple<int, std::string, int>>("SELECT client_id, key, created_at FROM session")) {
			int seconds_since_epoch = std::get<2>(session_tuple); // TODO use long instead of int
			std::chrono::seconds sec(seconds_since_epoch);
			std::chrono::time_point<std::chrono::system_clock> created_at(sec);
			FuzeHttp::Session session{
				.client_id = std::get<0>(session_tuple),
				.created_at = created_at
			};
			this->sessions.emplace(std::get<1>(session_tuple), std::move(session));
		}
	}
	void loadClients() {
		// TODO clear clients which have expired or dont have an account
		for (auto client_tuple : db->queryRows<std::tuple<int, std::optional<int>>>("SELECT id, account_id FROM client")) {
			Client client{
				.id = std::get<0>(client_tuple),
				.account_id = std::get<1>(client_tuple)
			};
			this->clients.emplace(std::get<0>(client_tuple), std::move(client));
		}
	}
	const std::chrono::duration<unsigned int> authorization_token_lifespan = std::chrono::days(365);
	std::unique_ptr<FuzeHttp::Secret> unique_secret;
	// friend class FuzeHttp::Server;
	// friend class WebsocketSession;
}; // class State

} // namespace FuzeHttp
