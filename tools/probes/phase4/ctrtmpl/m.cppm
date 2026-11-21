// GCC 16.2: a pre() on a template (function template, or member of a class template) exported from
// a module is not checked when an importer instantiates it; on a non-template it is. A
// contract_assert in the body is checked. Found 2026-11-21 (cross-shard transfer plan, task 4).
export module m;
export int where() noexcept;
export template <class T> int pre_on_template(T n) pre(n < 3) { return int(n); }            // not checked
export template <class T> int assert_in_template(T n) { contract_assert(n < 3); return int(n); }  // checked
export int pre_on_plain(int n) pre(n < 3) { return n; }                                       // checked
int where() noexcept { return 0; }
