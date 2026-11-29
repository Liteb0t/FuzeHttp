// Copyright (c) 2026, Fuze.page
// Fuze Human-oriented License v1
module;
#include <boost/beast/http/status.hpp>
#include "beast.hpp"
#include <any>
#include <expected>
#include <format>
#include <string>
export module FuzeHttp.Example.Resolvers;
import FuzeHttp.Example.State;
import FuzeHttp.Resolver;

export namespace FuzeHttp::Example {
struct ObjectResolver : Resolver<shared_state*, std::shared_ptr<TestObject>, int> {
	std::expected<std::any, FuzeHttp::Response> fetch(shared_state* state, int key, const std::optional<Client>& client) const override {
		if (state->objects.contains(key))
			return state->objects.at(key);
		else
			return std::unexpected(Response{.status=http::status::not_found, .error_message=std::format("Could not find object at {}", key)});
	}
};
struct ChildObjectResolver : Resolver<shared_state*, TestChildObject*, int, std::shared_ptr<TestObject>> {
	std::expected<std::any, FuzeHttp::Response> fetch(shared_state* state, int key, std::shared_ptr<TestObject> test_object, const std::optional<Client>& client) const override {
		if (test_object->child_object_id == key)
			return state->child_objects.at(key).get();
		else
			return std::unexpected(Response{.status=http::status::not_found, .error_message=std::format("Non matching child object {}", key)});
	}
};
}
