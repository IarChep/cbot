// Probe for the cross-shard transfer plan (2026-11-21): the reflection facts frozen<T> and
// [[=shard_safe]] rest on.
//   g++ -std=c++26 -freflection -fsyntax-only transfer.cpp
#include <meta>
#include <memory>
#include <string>

struct shard_safe {};

// 1. An annotation on a class template appertains to its specializations.
template <class T>
struct [[= shard_safe{}]] boxed {
  std::shared_ptr<const T> p;
};
static_assert(!std::meta::annotations_of_with_type(^^boxed<int>, ^^shard_safe).empty());

// 2. mutable members, final classes, polymorphic types.
struct m { mutable int c; int d; };
static_assert(std::meta::is_mutable_member(std::meta::nonstatic_data_members_of(^^m, std::meta::access_context::unchecked())[0]));
static_assert(!std::meta::is_mutable_member(std::meta::nonstatic_data_members_of(^^m, std::meta::access_context::unchecked())[1]));
struct base { virtual ~base() = default; };
struct leaf final : base {};
static_assert(std::meta::is_polymorphic_type(^^base) && !std::meta::is_final_type(^^base));
static_assert(std::meta::is_final_type(^^leaf));
static_assert(!std::meta::is_polymorphic_type(^^m));

// 3. A const-qualified template argument is visible as const (unique_ptr<const U>).
static_assert(std::meta::is_const_type(std::meta::template_arguments_of(^^std::unique_ptr<const int>)[0]));
static_assert(!std::meta::is_const_type(std::meta::template_arguments_of(^^std::unique_ptr<int>)[0]));

int main() {}
