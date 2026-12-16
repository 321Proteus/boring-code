#pragma once

#include <triton/ast.hpp>
#include <set>
#include <string>
#include <vector>

// Turns Triton expressions into text. Triton's own unroll() crashes on some expressions, and
// printing a shared subexpression at every place it is used can take exponential space. So anything
// long gets a name and a definition, which keeps the output small.
class ExpressionPrinter {
public:

    struct Text {
        std::string text;
        std::set<int> uses;     // definitions the text refers to
    };

    // A named input of the expressions, such as a register or a memory location
    int add_symbol(const std::string& readable);
    // What the Triton variable for a symbol has to be called
    static std::string alias(int symbol);

    Text print(const triton::ast::SharedAbstractNode& node);

    // The definitions a text depends on, directly or not, oldest first
    std::vector<std::string> definitions_for(const std::set<int>& uses) const;

private:
    Text shorten(Text text);
    int define(const std::string& name, const Text& value);

    struct Definition {
        std::string line;
        std::set<int> uses;
    };

    std::vector<Text> symbols;
    std::vector<Definition> definitions;
    int temporaries = 0;
    int locations = 0;
};
