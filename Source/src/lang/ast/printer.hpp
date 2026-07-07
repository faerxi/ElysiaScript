#pragma once

#include "node.hpp"

#include <ostream>
#include <string>

namespace elysc::ast {

/// Pretty-print an AST node to `os` with indented tree form.
/// Useful for debugging and golden-output tests.
class Printer {
public:
    explicit Printer(std::ostream& os, int indent_width = 2)
        : _os(os), _indent_width(indent_width) {}

    void print(const Node& node, int depth = 0);
    void print(const NodePtr& node, int depth = 0);

private:
    void indent(int depth);
    void print_param(const Param& p, int depth);
    void print_type_param(const TypeParam& tp, int depth);
    void print_arg(const Arg& a, int depth);
    void print_case_arm(const CaseArm& arm, int depth);
    void print_catch_arm(const CatchArm& arm, int depth);
    void print_struct_field(const StructField& f, int depth);

    std::ostream& _os;
    int           _indent_width;
};

/// Convenience: return an indented-tree string for a node.
[[nodiscard]] std::string dump(const Node& node, int indent_width = 2);
[[nodiscard]] std::string dump(const NodePtr& node, int indent_width = 2);

}  // namespace elysc::ast
