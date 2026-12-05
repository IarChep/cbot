// An importer of a that wraps the getter in its own exported inline template (two module levels).
export module b;
export import a;
export template <class S> inline bool has_service() noexcept { return service_ptr<S>() != nullptr; }
