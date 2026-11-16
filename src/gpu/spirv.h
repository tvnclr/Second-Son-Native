// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <initializer_list>
#include <map>
#include <string_view>
#include <vector>

#include <spirv/unified1/GLSL.std.450.h>
#include <spirv/unified1/spirv.hpp>

#include "base/types.h"

// Writes a SPIR-V module, the shader format Vulkan takes, instruction by instruction
// (src/gpu/spirv.cpp). It knows the format's layout rules and nothing about any source language:
//
//   * a module is a list of sections in a fixed order; the builder keeps one list per section and
//     joins them in Assemble();
//   * every type and every constant is declared once (asking again returns the same id);
//   * a function's local variables must open its first block: they are collected apart and put
//     there when the function ends. Code written while the "prologue" is selected lands between
//     those variables and the rest of the body, whenever it is written.
namespace Spirv {

using Id = u32;

class Module {
public:
    Module();

    Id NewId() { return next_id_++; }
    void Capability(spv::Capability capability);

    // Types.
    Id Void();
    Id Bool();
    Id Uint();
    Id Int();
    Id Float();
    Id Vector(Id component, u32 count);
    Id Array(Id element, u32 length);
    Id RuntimeArray(Id element);
    Id Struct(std::initializer_list<Id> members); // a new type on every call
    Id Pointer(spv::StorageClass storage, Id type);
    // Any other type, by its instruction and operands (images, samplers).
    Id Type(spv::Op op, std::initializer_list<u32> operands) { return Declared(op, operands, false); }

    // Constants.
    Id ConstU(u32 value);
    Id ConstI(s32 value);
    Id ConstF(float value);
    Id ConstBool(bool value);
    Id ConstComposite(Id type, std::initializer_list<Id> parts);
    Id Const(Id type, u32 value) { return Declared(spv::OpConstant, {type, value}, true); } // any scalar type

    // Module-level variables; all of them are listed as the entry point's interface.
    Id Global(Id type, spv::StorageClass storage);
    void Decorate(Id target, spv::Decoration decoration, std::initializer_list<u32> operands = {});
    void MemberDecorate(Id type, u32 member, spv::Decoration decoration,
                        std::initializer_list<u32> operands = {});
    void Name(Id id, std::string_view name);
    void EntryPoint(spv::ExecutionModel model, Id function, std::string_view name);
    void ExecutionMode(Id function, spv::ExecutionMode mode, std::initializer_list<u32> operands = {});

    // Functions, one at a time. BeginFunction opens the first block; `parameters`, when given,
    // receives one id per parameter type.
    Id BeginFunction(Id result_type, std::initializer_list<Id> parameter_types = {},
                     std::vector<Id>* parameters = nullptr);
    void EndFunction();
    Id Local(Id type, Id initializer = 0); // a variable of the current function
    void SelectPrologue(bool prologue);    // where the next instructions go (see above)
    void Label(Id label);                  // starts a block

    // One instruction with a result of `type`, and one without a result.
    Id Op(spv::Op op, Id type, std::initializer_list<u32> operands);
    Id Op(spv::Op op, Id type, const std::vector<u32>& operands);
    void Do(spv::Op op, std::initializer_list<u32> operands);
    void Do(spv::Op op, const std::vector<u32>& operands);
    Id Ext(GLSLstd450 instruction, Id type, std::initializer_list<u32> operands);
    Id Load(Id type, Id pointer) { return Op(spv::OpLoad, type, {pointer}); }
    void Store(Id pointer, Id value) { Do(spv::OpStore, {pointer, value}); }

    std::vector<u32> Assemble() const;

private:
    Id Declared(spv::Op op, std::initializer_list<u32> operands, bool has_type_operand);

    Id next_id_ = 1;
    Id glsl_ = 0;
    std::vector<u32> capabilities_, entry_points_, modes_, names_, decorations_, declarations_,
        functions_;
    std::map<std::vector<u32>, Id> declared_;
    std::vector<Id> globals_;
    // The function being written.
    std::vector<u32> locals_, prologue_, body_;
    std::vector<u32>* code_ = &body_;
    Id entry_label_ = 0;
};

} // namespace Spirv
