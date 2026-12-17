#include "stdafx.h"

#include "FragmentProgramDecompiler.h"

#include "Assembler/Passes/FP/RegisterAnnotationPass.h"
#include "Assembler/Passes/FP/RegisterDependencyPass.h"

#include "Emu/system_config.h"

#include <algorithm>

namespace rsx
{
	namespace fragment_program
	{
		using namespace rsx::assembler;

		static const std::string reg_table[] =
		{
			"wpos",
			"diff_color", "spec_color",
			"fogc",
			"tc0", "tc1", "tc2", "tc3", "tc4", "tc5", "tc6", "tc7", "tc8", "tc9",
			"ssa"
		};

		static const std::vector<RegisterRef> s_fp32_output_set =
		{
			{.reg {.id = 0, .f16 = false }, .mask = 0xf },
			{.reg {.id = 2, .f16 = false }, .mask = 0xf },
			{.reg {.id = 3, .f16 = false }, .mask = 0xf },
			{.reg {.id = 4, .f16 = false }, .mask = 0xf },
		};

		static const std::vector<RegisterRef> s_fp16_output_set =
		{
			{.reg {.id = 0, .f16 = true }, .mask = 0xf },
			{.reg {.id = 4, .f16 = true }, .mask = 0xf },
			{.reg {.id = 6, .f16 = true }, .mask = 0xf },
			{.reg {.id = 8, .f16 = true }, .mask = 0xf },
		};

		static const RegisterRef s_z_export_reg =
		{
			.reg {.id = 1, .f16 = false },
			.mask = (1u << 2)
		};
	}
}

using namespace rsx::fragment_program;
using namespace rsx::assembler;

// SIMD vector lanes
enum VectorLane : u8
{
	X = 0,
	Y = 1,
	Z = 2,
	W = 3,
};

std::vector<RegisterRef> get_fragment_program_output_set(u32 ctrl, u32 mrt_count)
{
	std::vector<RegisterRef> result;
	if (mrt_count > 0)
	{
		result = (ctrl & CELL_GCM_SHADER_CONTROL_32_BITS_EXPORTS)
			? s_fp32_output_set
			: s_fp16_output_set;

		result.resize(mrt_count);
	}

	if (ctrl & CELL_GCM_SHADER_CONTROL_DEPTH_EXPORT)
	{
		result.push_back(s_z_export_reg);
	}

	return result;
}

FragmentProgramDecompiler::FragmentProgramDecompiler(const RSXFragmentProgram &prog, u32& size)
	: m_size(size)
	, m_prog(prog)
{
	m_size = 0;
}

void FragmentProgramDecompiler::SetDst(std::string code, u32 flags)
{
	if (!src0.exec_if_eq && !src0.exec_if_gr && !src0.exec_if_lt) return;

	if (src1.scale)
	{
		std::string modifier;
		switch (src1.scale)
		{
		case 0: break;
		case 1: code = "(" + code + " * "; modifier = "2."; break;
		case 2: code = "(" + code + " * "; modifier = "4."; break;
		case 3: code = "(" + code + " * "; modifier = "8."; break;
		case 5: code = "(" + code + " / "; modifier = "2."; break;
		case 6: code = "(" + code + " / "; modifier = "4."; break;
		case 7: code = "(" + code + " / "; modifier = "8."; break;

		default:
			rsx_log.error("Bad scale: %d", u32{ src1.scale });
			break;
		}

		if (flags & OPFLAGS::skip_type_cast && dst.fp16 && device_props.has_native_half_support)
		{
			modifier = getHalfTypeName(1) + "(" + modifier + ")";
		}

		if (!modifier.empty())
		{
			code = code + modifier + ")";
		}
	}

	if (!dst.no_dest)
	{
		if (dst.fp16 && device_props.has_native_half_support && !(flags & OPFLAGS::skip_type_cast))
		{
			// Cast to native data type
			code = ClampValue(code, RSX_FP_PRECISION_HALF);
		}

		if (dst.saturate)
		{
			code = ClampValue(code, RSX_FP_PRECISION_SATURATE);
		}
		else if (dst.prec || dst.fp16)
		{
			// Fall back to native precision
			const auto out_prec = dst.prec ? dst.prec : (dst.fp16 ? RSX_FP_PRECISION_HALF : RSX_FP_PRECISION_REAL);

			switch (dst.opcode)
			{
			case RSX_FP_OPCODE_NRM:
			case RSX_FP_OPCODE_MAX:
			case RSX_FP_OPCODE_MIN:
			case RSX_FP_OPCODE_COS:
			case RSX_FP_OPCODE_SIN:
			case RSX_FP_OPCODE_REFL:
			case RSX_FP_OPCODE_FRC:
			case RSX_FP_OPCODE_LIT:
			case RSX_FP_OPCODE_LIF:
			case RSX_FP_OPCODE_LG2:
				break;
			case RSX_FP_OPCODE_MOV:
				// NOTE: Sometimes varying inputs from VS are out of range so do not exempt any input types, unless fp16 (Naruto UNS)
				if (dst.fp16 && src0.fp16 && src0.reg_type == RSX_FP_REGISTER_TYPE_TEMP)
					break;
				[[fallthrough]];
			default:
			{
				// UP2 produces exact halves, there is nothing to quantize.
				if (out_prec == RSX_FP_PRECISION_HALF && dst.opcode == RSX_FP_OPCODE_UP2)
				{
					break;
				}

				// fp16 precsion flag on f32 register; replace with precision clamp to match real hardware.
				if (out_prec == RSX_FP_PRECISION_HALF && !dst.fp16)
				{
					code = "_builtin_f16_32_clamp(" + code + ")";
					break;
				}

				// Native type already has fp16 clamped (input must have been cast)
				if (out_prec == RSX_FP_PRECISION_HALF &&
					dst.fp16 &&
					device_props.has_native_half_support)
				{
					break;
				}

				// clamp value to allowed range
				code = ClampValue(code, out_prec);
				break;
			}
			}
		}
	}

	opflags = flags;
	code += (flags & OPFLAGS::no_src_mask) ? "" : "$m";

	if (dst.no_dest)
	{
		if (dst.set_cond)
		{
			AddCode("$ifcond " + m_parr.AddParam(PF_PARAM_NONE, getFloatTypeName(4), "cc" + std::to_string(src0.cond_mod_reg_index)) + "$m = " + code + ";");
		}
		else
		{
			AddCode("$ifcond " + code + ";");
		}

		return;
	}

	const std::string dest = AddReg(dst.dest_reg, !!dst.fp16) + "$m";
	const std::string decoded_dest = Format(dest);

	AddCodeCond(decoded_dest, code);
	//AddCode("$ifcond " + dest + code + (append_mask ? "$m;" : ";"));

	if (dst.set_cond)
	{
		AddCode(m_parr.AddParam(PF_PARAM_NONE, getFloatTypeName(4), "cc" + std::to_string(src0.cond_mod_reg_index)) + "$m = " + dest + ";");
	}

	const u32 reg_index = dst.fp16 ? (dst.dest_reg >> 1) : dst.dest_reg;
	if (dst.opcode == RSX_FP_OPCODE_MOV &&
		src0.reg_type == RSX_FP_REGISTER_TYPE_TEMP &&
		src0.tmp_reg_index == reg_index)
	{
		// The register did not acquire any new data
		// Common in code with structures like r0.xy = r0.xy
		// Unsure why such code would exist, maybe placeholders for dynamically generated shader code?
		if (decoded_dest == Format(code))
		{
			return;
		}
	}
}

void FragmentProgramDecompiler::AddFlowOp(const std::string& code)
{
	//Flow operations can only consider conditionals and have no dst

	if (src0.exec_if_gr && src0.exec_if_lt && src0.exec_if_eq)
	{
		AddCode(code + ";");
		return;
	}
	else if (!src0.exec_if_gr && !src0.exec_if_lt && !src0.exec_if_eq)
	{
		AddCode("//" + code + ";");
		return;
	}

	//We have a conditional expression
	std::string cond = GetRawCond();

	AddCode("if (any(" + cond + ")) " + code + ";");
}

void FragmentProgramDecompiler::AddCode(const std::string& code)
{
	main.append(m_code_level, '\t') += Format(code) + "\n";
}

std::string FragmentProgramDecompiler::GetMask() const
{
	std::string ret;
	ret.reserve(5);

	static constexpr std::string_view dst_mask = "xyzw";

	ret += '.';
	if (dst.mask_x) ret += dst_mask[0];
	if (dst.mask_y) ret += dst_mask[1];
	if (dst.mask_z) ret += dst_mask[2];
	if (dst.mask_w) ret += dst_mask[3];

	return ret == "."sv || ret == ".xyzw"sv ? "" : (ret);
}

std::string FragmentProgramDecompiler::AddReg(u32 index, bool fp16)
{
	const std::string type_name = (fp16 && device_props.has_native_half_support)? getHalfTypeName(4) : getFloatTypeName(4);
	const std::string reg_name = std::string(fp16 ? "h" : "r") + std::to_string(index);

	return m_parr.AddParam(PF_PARAM_NONE, type_name, reg_name, type_name + "(0.)");
}

bool FragmentProgramDecompiler::HasReg(u32 index, bool fp16)
{
	const std::string type_name = (fp16 && device_props.has_native_half_support)? getHalfTypeName(4) : getFloatTypeName(4);
	const std::string reg_name = std::string(fp16 ? "h" : "r") + std::to_string(index);

	return m_parr.HasParam(PF_PARAM_NONE, type_name, reg_name);
}

std::string FragmentProgramDecompiler::AddCond()
{
	return m_parr.AddParam(PF_PARAM_NONE, getFloatTypeName(4), "cc" + std::to_string(src0.cond_reg_index));
}

std::string FragmentProgramDecompiler::AddConst()
{
	ensure(m_instruction->length == 8);
	const u32 constant_id = m_instruction->addr + 16;
	u32 index = umax;

	if (auto found = m_constant_offsets.find(constant_id);
		found != m_constant_offsets.end())
	{
		index = found->second;
	}
	else
	{
		index =::size32(properties.constant_offsets);
		properties.constant_offsets.push_back(constant_id);
		m_constant_offsets[constant_id] = index;
	}

	// Return the next offset index
	return "_fetch_constant(" + std::to_string(index) + ")";
}

std::string FragmentProgramDecompiler::AddTex()
{
	properties.has_tex_op = true;

	std::string sampler;
	switch (m_prog.get_texture_dimension(dst.tex_num))
	{
	case rsx::texture_dimension_extended::texture_dimension_1d:
		properties.has_tex1D = true;
		sampler = "sampler1D";
		break;
	case rsx::texture_dimension_extended::texture_dimension_cubemap:
		properties.has_tex3D = true;
		sampler = "samplerCube";
		break;
	case rsx::texture_dimension_extended::texture_dimension_2d:
		properties.has_tex2D = true;
		sampler = "sampler2D";
		break;
	case rsx::texture_dimension_extended::texture_dimension_3d:
		properties.has_tex3D = true;
		sampler = "sampler3D";
		break;
	}

	opflags |= OPFLAGS::texture_ref;
	return m_parr.AddParam(PF_PARAM_UNIFORM, sampler, std::string("tex") + std::to_string(dst.tex_num));
}

std::string FragmentProgramDecompiler::AddX2d()
{
	return m_parr.AddParam(PF_PARAM_NONE, getFloatTypeName(4), "x2d", Format("$float4(0.)"));
}

std::string FragmentProgramDecompiler::ClampValue(const std::string& code, u32 precision)
{
	// FP16 is expected to overflow a lot easier at 0+-65504
	// FP32 can still work up to 0+-3.4E38
	// See http://http.download.nvidia.com/developer/Papers/2005/FP_Specials/FP_Specials.pdf

	if (precision > 1 && precision < 5)
	{
		// Define precision_clamp
		properties.has_clamp = true;
	}

	switch (precision)
	{
	case RSX_FP_PRECISION_REAL:
		// Full 32-bit precision
		break;
	case RSX_FP_PRECISION_HALF:
		return "clamp16(" + code + ")";
	case RSX_FP_PRECISION_FIXED12:
		return "precision_clamp(" + code + ", -2., 2.)";
	case RSX_FP_PRECISION_FIXED9:
		return "precision_clamp(" + code + ", -1., 1.)";
	case RSX_FP_PRECISION_SATURATE:
		return "precision_clamp(" + code + ", 0., 1.)";
	case RSX_FP_PRECISION_UNKNOWN:
		// Doesn't seem to do anything to the input from hw tests, same as 0
		break;
	default:
		rsx_log.error("Unexpected precision modifier (%d)\n", precision);
		break;
	}

	return code;
}

bool FragmentProgramDecompiler::DstExpectsSca() const
{
	int writes = 0;

	if (dst.mask_x) writes++;
	if (dst.mask_y) writes++;
	if (dst.mask_z) writes++;
	if (dst.mask_w) writes++;

	return (writes == 1);
}

std::string FragmentProgramDecompiler::Format(const std::string& code, bool ignore_redirects)
{
	// Operands and conditions expand first. Their text can carry type tokens, which the second pass resolves.
	const std::pair<std::string_view, std::function<std::string()>> operand_list[] =
	{
		{ "$$", []() -> std::string { return "$$"; } }, // Keep escapes for the type pass
		{ "$0", [this]() -> std::string {return GetSRC<SRC0>(src0);} },
		{ "$1", [this]() -> std::string {return GetSRC<SRC1>(src1);} },
		{ "$2", [this]() -> std::string {return GetSRC<SRC2>(src2);} },
		{ "$t", [this]() -> std::string { return "tex" + std::to_string(dst.tex_num);} },
		{ "$_i", [this]() -> std::string {return std::to_string(dst.tex_num);} },
		{ "$m", std::bind(std::mem_fn(&FragmentProgramDecompiler::GetMask), this) },
		{ "$ifcond ", [this]() -> std::string
			{
				const std::string& cond = GetCond();
				if (cond == "true") return "";
				return "if(" + cond + ") ";
			}
		},
		{ "$cond", std::bind(std::mem_fn(&FragmentProgramDecompiler::GetCond), this) },
		{ "$_c", std::bind(std::mem_fn(&FragmentProgramDecompiler::AddConst), this) }
	};

	const std::pair<std::string_view, std::function<std::string()>> type_list[] =
	{
		{ "$$", []() -> std::string { return "$"; } },
		{ "$float4", [this]() -> std::string { return getFloatTypeName(4); } },
		{ "$float3", [this]() -> std::string { return getFloatTypeName(3); } },
		{ "$float2", [this]() -> std::string { return getFloatTypeName(2); } },
		{ "$float_t", [this]() -> std::string { return getFloatTypeName(1); } },
		{ "$half4", [this]() -> std::string { return getHalfTypeName(4); } },
		{ "$half3", [this]() -> std::string { return getHalfTypeName(3); } },
		{ "$half2", [this]() -> std::string { return getHalfTypeName(2); } },
		{ "$half_t", [this]() -> std::string { return getHalfTypeName(1); } },
		{ "$Ty", [this]() -> std::string { return (!device_props.has_native_half_support || !dst.fp16)? getFloatTypeName(4) : getHalfTypeName(4); } }
	};

	if (!ignore_redirects)
	{
		//Special processing redirects
		switch (dst.opcode)
		{
		case RSX_FP_OPCODE_TEXBEM:
		case RSX_FP_OPCODE_TXPBEM:
		{
			//Redirect parameter 0 to the x2d temp register for TEXBEM
			//TODO: Organize this a little better
			std::pair<std::string_view, std::string> repl[] = { { "$0", "x2d" } };
			std::string result = fmt::replace_all(code, repl);

			return fmt::replace_all(fmt::replace_all(result, operand_list), type_list);
		}
		}
	}

	return fmt::replace_all(fmt::replace_all(code, operand_list), type_list);
}

std::string FragmentProgramDecompiler::GetRawCond()
{
	static constexpr std::string_view f = "xyzw";
	const auto zero = "$float4(0.)";

	std::string swizzle, cond;
	swizzle.reserve(5);
	swizzle += '.';
	swizzle += f[src0.cond_swizzle_x];
	swizzle += f[src0.cond_swizzle_y];
	swizzle += f[src0.cond_swizzle_z];
	swizzle += f[src0.cond_swizzle_w];

	if (swizzle == ".xyzw"sv)
	{
		swizzle.clear();
	}

	if (src0.exec_if_gr && src0.exec_if_eq)
		cond = compareFunction(COMPARE::SGE, AddCond() + swizzle, zero);
	else if (src0.exec_if_lt && src0.exec_if_eq)
		cond = compareFunction(COMPARE::SLE, AddCond() + swizzle, zero);
	else if (src0.exec_if_gr && src0.exec_if_lt)
		cond = compareFunction(COMPARE::SNE, AddCond() + swizzle, zero);
	else if (src0.exec_if_gr)
		cond = compareFunction(COMPARE::SGT, AddCond() + swizzle, zero);
	else if (src0.exec_if_lt)
		cond = compareFunction(COMPARE::SLT, AddCond() + swizzle, zero);
	else //if(src0.exec_if_eq)
		cond = compareFunction(COMPARE::SEQ, AddCond() + swizzle, zero);

	return cond;
}

std::string FragmentProgramDecompiler::GetCond()
{
	if (src0.exec_if_gr && src0.exec_if_lt && src0.exec_if_eq)
	{
		return "true";
	}
	else if (!src0.exec_if_gr && !src0.exec_if_lt && !src0.exec_if_eq)
	{
		return "false";
	}

	return "any(" + GetRawCond() + ")";
}

void FragmentProgramDecompiler::AddCodeCond(const std::string& lhs, const std::string& rhs)
{
	if (src0.exec_if_gr && src0.exec_if_lt && src0.exec_if_eq)
	{
		AddCode(lhs + " = " + rhs + ";");
		return;
	}

	if (!src0.exec_if_gr && !src0.exec_if_lt && !src0.exec_if_eq)
	{
		AddCode("//" + lhs + " = " + rhs + ";");
		return;
	}

	std::string src_prefix;
	if (device_props.has_native_half_support && !this->dst.fp16)
	{
		// Target is not fp16 but src might be
		// Usually vecX a = f16vecX b is fine, but causes operator overload issues when used in a mix/lerp function
		// mix(f32, f16, bvec) causes compiler issues
		// NOTE: If dst is fp16 the src will already have been cast to match so this is not a problem in that case

		bool src_is_fp16 = false;
		if ((opflags & (OPFLAGS::texture_ref | OPFLAGS::src_cast_f32)) == 0 &&
			rhs.find("$0") != umax)
		{
			// Texture sample operations are full-width and are exempt
			src_is_fp16 = (src0.fp16 && src0.reg_type == RSX_FP_REGISTER_TYPE_TEMP);

			if (src_is_fp16 && rhs.find("$1") != umax)
			{
				// References operand 1
				src_is_fp16 = (src1.fp16 && src1.reg_type == RSX_FP_REGISTER_TYPE_TEMP);

				if (src_is_fp16 && rhs.find("$2") != umax)
				{
					// References operand 2
					src_is_fp16 = (src2.fp16 && src2.reg_type == RSX_FP_REGISTER_TYPE_TEMP);
				}
			}
		}

		if (src_is_fp16)
		{
			// LHS argument is of native half type, need to cast to proper type!
			if (rhs[0] != '(')
			{
				// Upcast inputs to processing function instead
				opflags |= OPFLAGS::src_cast_f32;
			}
			else
			{
				// No need to add explicit casts all over the place, just cast the result once
				src_prefix = "$Ty";
			}
		}
	}

	// NOTE: x = _select(x, y, cond) is equivalent to x = cond? y : x;
	const auto dst_var = ShaderVariable(lhs);
	const auto raw_cond = dst_var.add_mask(GetRawCond());
	const auto cond = dst_var.match_size(raw_cond);
	AddCode(lhs + " = _select(" + lhs + ", " + src_prefix + rhs + ", " + cond + ");");
}

template<typename T> std::string FragmentProgramDecompiler::GetSRC(T src)
{
	std::string ret;
	u32 precision_modifier = 0;
	u32 register_index = umax;

	if constexpr (std::is_same_v<T, SRC0>)
	{
		precision_modifier = src1.src0_prec_mod;
		register_index = 0;
	}
	else if constexpr (std::is_same_v<T, SRC1>)
	{
		precision_modifier = src1.src1_prec_mod;
		register_index = 1;
	}
	else if constexpr (std::is_same_v<T, SRC2>)
	{
		precision_modifier = src1.src2_prec_mod;
		register_index = 2;
	}

	switch (src.reg_type)
	{
	case RSX_FP_REGISTER_TYPE_TEMP:
		if (src.fp16 && precision_modifier == RSX_FP_PRECISION_HALF)
		{
			// clamp16() is not a cheap operation when emulated; avoid at all costs
			precision_modifier = RSX_FP_PRECISION_REAL;
		}

		ret += AddReg(src.tmp_reg_index, src.fp16);

		if (opflags & OPFLAGS::src_cast_f32 && src.fp16 && device_props.has_native_half_support)
		{
			// Upconvert if there is a chance for ambiguity
			ret = "$float4(" + ret + ")";
		}

		break;

	case RSX_FP_REGISTER_TYPE_INPUT:
	{
		// NOTE: Hw testing showed the following:
		// 1. Reading from registers 1 and 2 (COL0 and COL1) is clamped to (0, 1)
		// 2. Reading from registers 4-12 (inclusive) is not clamped, but..
		// 3. If the texcoord control mask is enabled, the last 2 values are always 0 and hpos.w!
		// 4. [A0 + N] addressing can be applied to dynamically sample texture coordinates.
		// - This is explained in NV_fragment_program2 specification page, Fragment Attributes section.
		// - There is no instruction that writes to the address register directly, it is supposed to be the loop counter!
		u32 register_id = src2.use_index_reg ? (src2.addr_reg + 4) : dst.src_attr_reg_num;
		const std::string reg_var = (register_id < std::size(reg_table))? reg_table[register_id] : "unk";
		bool insert = true;

		if (reg_var == "unk")
		{
			m_is_valid_ucode = false;
			insert = false;
		}

		if (src2.use_index_reg && m_loop_count)
		{
			// Dynamically load the input
			register_id = 0xFF;
		}

		switch (register_id)
		{
		case 0x00:
		{
			// WPOS
			ret += reg_table[0];
			insert = false;
			break;
		}
		case 0x01:
		case 0x02:
		{
			// COL0, COL1
			ret += "_saturate(" + reg_var + ")";
			precision_modifier = RSX_FP_PRECISION_REAL;
			break;
		}
		case 0x03:
		{
			// FOGC
			ret += reg_var;
			break;
		}
		case 0x4:
		case 0x5:
		case 0x6:
		case 0x7:
		case 0x8:
		case 0x9:
		case 0xA:
		case 0xB:
		case 0xC:
		case 0xD:
		{
			// TEX0 - TEX9
			// Texcoord 2d mask seems to reset the last 2 arguments to 0 and w if set

			// Opt: Skip emitting w dependency unless w coord is actually being sampled
			ensure(register_index != umax);
			const auto lane_mask = FP::get_src_vector_lane_mask_shuffled(m_prog, m_instruction, register_index);
			const auto touches_z = !!(lane_mask & (1u << 2));
			const bool touches_w = !!(lane_mask & (1u << 3));

			const u8 texcoord = u8(register_id) - 4;
			if (m_prog.texcoord_is_point_coord(texcoord))
			{
				// Point sprite coord generation. Stacks with the 2D override mask.
				if (!m_prog.texcoord_is_2d(texcoord))
				{
					ret += "$float4(gl_PointCoord, 1., 0.)";
				}
				else if (!touches_w)
				{
					ret += "$float4(gl_PointCoord, 0., 0.)";
				}
				else
				{
					ret += "$float4(gl_PointCoord, 0., in_w)";
					properties.has_w_access = true;
				}
			}
			else if (src2.perspective_corr)
			{
				// Perspective correct flag multiplies the result by 1/w
				if (m_prog.texcoord_is_2d(texcoord))
				{
					ret += "$float4(" + reg_var + ".xy * gl_FragCoord.w, 0., 1.)";
				}
				else
				{
					ret += "(" + reg_var + " * gl_FragCoord.w)";
				}
			}
			else
			{
				const bool skip_zw_load = !touches_z && !touches_w;
				if (!m_prog.texcoord_is_2d(texcoord) || skip_zw_load)
				{
					ret += reg_var;
				}
				else if (!touches_w)
				{
					ret += "$float4(" + reg_var + ".xy, 0., 0.)";
				}
				else
				{
					ret += "$float4(" + reg_var + ".xy, 0., in_w)";
					properties.has_w_access = true;
				}
			}
			break;
		}
		case 0xFF:
		{
			if (m_loop_count > 1)
			{
				// Afaik there is only one address/loop register on NV40
				rsx_log.error("Nested loop with indexed load was detected. Report this to developers!");
			}

			if (m_prog.texcoord_control_mask)
			{
				// This would require more work if it exists. It cannot be determined at compile time and has to be part of _indexed_load() subroutine.
				rsx_log.error("Indexed load with control override mask detected. Report this to developers!");
			}

			const auto load_cmd = fmt::format("_indexed_load(i%u + %u)", m_loop_count - 1, src2.addr_reg);
			properties.has_dynamic_register_load = true;
			insert = false;

			if (src2.perspective_corr)
			{
				ret += "(" + load_cmd + " * gl_FragCoord.w)";
			}
			else
			{
				ret += load_cmd;
			}
			break;
		}
		default:
		{
			// SSA (winding direction register)
			// UNK
			if (reg_var == "unk")
			{
				rsx_log.error("Bad src reg num: %d", u32{ register_id });
			}

			ret += reg_var;
			precision_modifier = RSX_FP_PRECISION_REAL;
			break;
		}
		}

		if (insert)
		{
			m_parr.AddParam(PF_PARAM_IN, getFloatTypeName(4), reg_var);
		}

		properties.in_register_mask |= (1 << register_id);
	}
	break;

	case RSX_FP_REGISTER_TYPE_CONSTANT:
		ret += AddConst();
		break;

	case RSX_FP_REGISTER_TYPE_UNKNOWN: // ??? Used by a few games, what is it?
		rsx_log.error("[FP] Invalid Src type 3 used, opcode=0x%X, dst=0x%X s0=0x%X s1=0x%X s2=0x%X",
				dst.opcode, dst.HEX, src0.HEX, src1.HEX, src2.HEX);

		// This is not some special type, it is a bug indicating memory corruption
		// Shaders that are even slightly off do not execute on realhw to any meaningful degree
		m_is_valid_ucode = false;
		ret += "src3";
		precision_modifier = RSX_FP_PRECISION_REAL;
		break;

	default:
		rsx_log.fatal("Bad src type %d", u32{ src.reg_type });
		break;
	}

	static constexpr std::string_view f = "xyzw";

	std::string swizzle;
	swizzle.reserve(5);
	swizzle += '.';
	swizzle += f[src.swizzle_x];
	swizzle += f[src.swizzle_y];
	swizzle += f[src.swizzle_z];
	swizzle += f[src.swizzle_w];

	if (swizzle != ".xyzw"sv)
	{
		ret += swizzle;
	}

	// Warning: Modifier order matters. e.g neg should be applied after precision clamping (tested with Naruto UNS)
	const bool precision_before_abs = precision_modifier == RSX_FP_PRECISION_SATURATE;
	if (precision_before_abs) ret = ClampValue(ret, precision_modifier);
	if (src.abs) ret = "abs(" + ret + ")";
	if (precision_modifier && !precision_before_abs) ret = ClampValue(ret, precision_modifier);
	if (src.neg) ret = "-" + ret;

	return ret;
}

std::string FragmentProgramDecompiler::BuildCode()
{
	// Shader validation
	// Shader must at least write to one output for the body to be considered valid

	const bool fp16_out = !(m_prog.ctrl & CELL_GCM_SHADER_CONTROL_32_BITS_EXPORTS);
	const std::string float4_type = (fp16_out && device_props.has_native_half_support)? getHalfTypeName(4) : getFloatTypeName(4);
	const std::string init_value = float4_type + "(0.)";
	std::array<std::string, 4> output_register_names;

	// Holder for any "cleanup" before exiting main
	std::stringstream main_epilogue;

	// Check depth export
	if (m_prog.ctrl & CELL_GCM_SHADER_CONTROL_DEPTH_EXPORT)
	{
		// Hw tests show that the depth export register is default-initialized to 0 and not wpos.z!!
		m_parr.AddParam(PF_PARAM_NONE, getFloatTypeName(4), "r1", init_value);
	}

	// Add the color output registers. They are statically written to and have guaranteed initialization (except r1.z which == wpos.z)
	// This can be used instead of an explicit clear pass in some games (Motorstorm)
	if (!fp16_out)
	{
		output_register_names = { "r0", "r2", "r3", "r4" };
	}
	else
	{
		output_register_names = { "h0", "h4", "h6", "h8" };
	}

	for (u32 n = 0; n < 4; ++n)
	{
		const auto& reg_name = output_register_names[n];
		if (!m_parr.HasParam(PF_PARAM_NONE, float4_type, reg_name))
		{
			m_parr.AddParam(PF_PARAM_NONE, float4_type, reg_name, init_value);
		}

		if (n >= m_prog.mrt_buffers_count)
		{
			// Skip gather
			continue;
		}

		// Emit debug warning. Useful to diagnose regressions, but should be removed in future.
		rsx_log.warning("ROP reads from %s without writing to it. Final value will be gathered.", reg_name);
	}

	if (properties.has_dynamic_register_load)
	{
		// Since the registers will be loaded dynamically, declare all of them
		for (int i = 0; i < 10; ++i)
		{
			m_parr.AddParam(PF_PARAM_IN, getFloatTypeName(4), reg_table[i + 4]);
		}
	}

	if (!properties.constant_offsets.empty())
	{
		const std::string var_name = fmt::format("fc[%llu]", properties.constant_offsets.size());
		m_parr.AddParam(PF_PARAM_CONST, getFloatTypeName(4), var_name);
	}

	std::stringstream OS;

	if (!m_is_valid_ucode)
	{
		// If the code is broken, do not compile. Simply NOP main and write empty outputs
		m_parr.params[PF_PARAM_UNIFORM].clear();
		insertHeader(OS);
		OS << "\n";
		insertConstants(OS);
		OS << "\n";
		OS << "void main()\n";
		OS << "{\n";
		OS << "#if 0\n";
		OS << main << "\n";
		OS << "#endif\n";
		OS << "	discard;\n";
		OS << "}\n";

		// Don't consume any args
		m_parr.Clear();
		return OS.str();
	}

	insertHeader(OS);
	OS << "\n";
	insertConstants(OS);
	OS << "\n";
	insertInputs(OS);
	OS << "\n";
	insertOutputs(OS);
	OS << "\n";

	// Insert global function definitions
	insertGlobalFunctions(OS);

	std::string float4 = getFloatTypeName(4);
	const bool glsl = float4 == "vec4";

	// RSX compares f32 denormals by value. If the host flushes the denormals (FTZ) then we have to emulate them.
	if (device_props.supports_denorm_preserve_f32 || device_props.shader_precision != gpu_preset_level::ultra)
	{
		OS <<
		"#define _builtin_seq equal\n"
		"#define _builtin_sne notEqual\n"
		"#define _builtin_sgt greaterThan\n"
		"#define _builtin_sge greaterThanEqual\n"
		"#define _builtin_slt lessThan\n"
		"#define _builtin_sle lessThanEqual\n\n";
	}
	else
	{
		// The host compare is only wrong when both operands are zero or denormal, where it sees 0 vs 0.
		// We can append a special condition via an integer sort key on the raw bits as a workaround.
		// Specials are already handled by the floating point comparison (i.e NaNs, INFs) so the key only differentiates denorms.
		OS <<
		"ivec4 _builtin_f32_key(const in vec4 x)\n"
		"{\n"
		"	const ivec4 s = floatBitsToInt(x);\n"
		"	const ivec4 sign = s >> 31;\n"
		"	return ((s & 0x7fffffff) ^ sign) - sign;\n" // Sign-magnitude to two's complement, -0 == +0
		"}\n\n"

		"bvec4 _builtin_seq(const in vec4 a, const in vec4 b) { return bvec4(uvec4(equal(a, b)) & uvec4(equal(_builtin_f32_key(a), _builtin_f32_key(b)))); }\n"
		"bvec4 _builtin_sne(const in vec4 a, const in vec4 b) { return bvec4(uvec4(notEqual(a, b)) | uvec4(notEqual(_builtin_f32_key(a), _builtin_f32_key(b)))); }\n"
		"bvec4 _builtin_sgt(const in vec4 a, const in vec4 b) { return bvec4(uvec4(greaterThanEqual(a, b)) & uvec4(greaterThan(_builtin_f32_key(a), _builtin_f32_key(b)))); }\n"
		"bvec4 _builtin_sge(const in vec4 a, const in vec4 b) { return bvec4(uvec4(greaterThanEqual(a, b)) & uvec4(greaterThanEqual(_builtin_f32_key(a), _builtin_f32_key(b)))); }\n"
		"bvec4 _builtin_slt(const in vec4 a, const in vec4 b) { return bvec4(uvec4(lessThanEqual(a, b)) & uvec4(lessThan(_builtin_f32_key(a), _builtin_f32_key(b)))); }\n"
		"bvec4 _builtin_sle(const in vec4 a, const in vec4 b) { return bvec4(uvec4(lessThanEqual(a, b)) & uvec4(lessThanEqual(_builtin_f32_key(a), _builtin_f32_key(b)))); }\n\n";
	}

	if (properties.has_clamp)
	{
		std::string precision_func =
		"$float4 precision_clamp(const in $float4 x, const in float _min, const in float _max)\n"
		"{\n"
		"	const uvec4 m = floatBitsToUint(x) & 0x7fffffffu;\n"                                         // Abs
		"	const vec4 v = _select(x, $float4(0.), greaterThan(m - 0x00800000u, uvec4(0x7f000000u)));\n" // Flush NaNs, -0 and denorms to +0
		"	return clamp(v, _min, _max);\n"
		"}\n\n";

		if (device_props.has_native_half_support)
		{
			precision_func +=
			"$half4 precision_clamp(const in $half4 x, const in float _min, const in float _max)\n"
			"{\n"
			"	const bvec4 flush = not(greaterThan(abs(x), $half4(0.)));\n"  // Only ever true for NaNs and +-0. f16 denorms kept
			"	const $half4 v = _select(x, $half4(0.), flush);\n"            // Flush NaNs and -0 to +0
			"	return clamp(v, $half_t(_min), $half_t(_max));\n"
			"}\n\n";
		}

		OS << Format(precision_func);
	}

	// F16 conversion is determined by the precision level and host caps
	const bool low_precision = device_props.shader_precision == gpu_preset_level::low;
	std::string clamp_func;

	clamp_func +=
		"#define _builtin_f16_trunc(x) uintBitsToFloat(floatBitsToUint(x) & 0xffffe000u)\n";

	if (device_props.has_native_half_support)
	{
		if (low_precision)
		{
			// Raw host casts. Rounds to nearest and overflows from 65520, P16R rounds as well.
			clamp_func +=
			"#define clamp16(x) $half4(x)\n"
			"#define _builtin_f16_32_clamp clamp16\n";
		}
		else
		{
			// Truncating to 10 mantissa bits makes the host conversion match RSX a bit better.
			clamp_func +=
			"\n"
			"$half4 clamp16(const in $float4 x) { return $half4(_builtin_f16_trunc(x)); }\n"
			"$half4 clamp16(const in $half4 x) { return x; }\n\n";
		}
	}
	else if (glsl && device_props.supports_spirv_intrinsics && low_precision)
	{
		// OpQuantizeToF16 rounds to nearest and may flush f16 denormals.
		// Truncating to 10 mantissa bits first makes it slightly more accurate.
		clamp_func +=
		"#define clamp16(x) _builtin_f16_quantize(_builtin_f16_trunc(x))\n";
	}
	else if (glsl)
	{
		// Accurate float to half clamping (preserves IEEE-754 NaN)
		clamp_func +=
		"#define clamp16 _builtin_f16_sw_quantize\n\n"

		"vec4 _builtin_f16_sw_quantize(const in vec4 val)\n"
		"{\n"
		"	const uvec4 raw = floatBitsToUint(val);\n"
		"	const vec4 normal = uintBitsToFloat(raw & 0xffffe000u);\n"
		"	const vec4 truncated = trunc(normal * 16777216.) * (1. / 16777216.);\n"        // Truncates mantissa to 10 bits
		"	const vec4 inf4 = val * 1e35;\n"                                               // Signed inf+nan shorthand
		"	const bvec4 ovf = greaterThanEqual(raw & 0x7fffffffu, uvec4(0x47800000u));\n"  // Combined INF+NaN check
		"	return _select(truncated, inf4, ovf);\n"
		"}\n\n";
	}
	else
	{
		// Unimplemented
		clamp_func +=
			"#define clamp16(x) (x)\n"
			"#define _builtin_f16_32_clamp(x) (x)\n";
	}

	if (glsl && !(device_props.has_native_half_support && low_precision))
	{
		// P16R does not round, so it should not quantize, only clamp + flush denorms
		clamp_func +=
		"\n"
		"vec4 _builtin_f16_32_clamp(const in vec4 val)\n"
		"{\n"
		"	const uvec4 raw = floatBitsToUint(val);\n"
		"	const vec4 flushed = _select(val, vec4(0.), equal(raw & 0x7f800000u, uvec4(0u)));\n" // Denormals are zero for F16_32 clamping
		"	const bvec4 ovf = greaterThanEqual(abs(val), vec4(65536.));\n"
		"	const vec4 inf4 = val * 1e35;\n"
		"	return _select(flushed, inf4, ovf);\n"
		"}\n\n";
	}

	OS << Format(clamp_func);

	OS <<
	"#define _builtin_log2 log2\n"
	"#define _builtin_normalize(x) (length(x) > 0? normalize(x) : x)\n" // HACK!! Workaround for some games that generate NaNs unless texture filtering exactly matches PS3 (BFBC)
	"#define _builtin_sqrt(x) sqrt(abs(x))\n"
	"#define _builtin_rcp(x) (1. / x)\n"
	"#define _builtin_rsq(x) (1. / _builtin_sqrt(x))\n"
	"#define _builtin_div(x, y) (x / y)\n"
	"#define _builtin_lerp mix\n";

	if (device_props.has_low_precision_rounding)
	{
		// NVIDIA has terrible rounding errors interpolating constant values across vertices with different w
		// PS3 games blindly rely on interpolating a constant to not change the values
		// Calling floor/equality will fail randomly causing a moire pattern
		OS <<
		"#define _builtin_floor(x) floor(x + 0.000001)\n\n";
	}
	else
	{
		OS <<
		"#define _builtin_floor floor\n\n";
	}

	if (properties.has_pkg)
	{
		OS <<
		"vec4 _builtin_pkg(const in vec4 value)\n"
		"{\n"
		"	vec4 convert = linear_to_srgb(value);\n"
		"	return uintBitsToFloat(packUnorm4x8(convert)).xxxx;\n"
		"}\n\n";
	}

	if (properties.has_upg)
	{
		OS <<
		"vec4 _builtin_upg(const in float value)\n"
		"{\n"
		"	vec4 raw = unpackUnorm4x8(floatBitsToUint(value));\n"
		"	return srgb_to_linear(raw);\n"
		"}\n\n";
	}

	if (properties.has_divsq)
	{
		// Define RSX-compliant DIVSQ
		// If the numerator is 0, the result is always 0 even if the denominator is 0
		// NOTE: This operation is component-wise and cannot be accelerated with lerp/mix because these always return NaN if any of the choices is NaN
		std::string divsq_func =
			"$float4 _builtin_divsq($float4 a, float b)\n"
			"{\n"
			"	$float4 tmp = a / _builtin_sqrt(b);\n"
			"	$float4 choice = abs(a);\n";

		if (glsl)
		{
			divsq_func +=
				"	return _select(a, tmp, greaterThan(choice, vec4(0.)));\n";
		}
		else
		{
			divsq_func +=
				"	if (choice.x > 0.) a.x = tmp.x;\n"
				"	if (choice.y > 0.) a.y = tmp.y;\n"
				"	if (choice.z > 0.) a.z = tmp.z;\n"
				"	if (choice.w > 0.) a.w = tmp.w;\n"
				"	return a;\n";
		}

		divsq_func +=
			"}\n\n";

		OS << Format(divsq_func);
	}

	if (properties.has_dynamic_register_load)
	{
		OS <<
		"vec4 _indexed_load(int index)\n"
		"{\n"
		"	switch (index)\n"
		"	{\n"
		"		case 0: return tc0;\n"
		"		case 1: return tc1;\n"
		"		case 2: return tc2;\n"
		"		case 3: return tc3;\n"
		"		case 4: return tc4;\n"
		"		case 5: return tc5;\n"
		"		case 6: return tc6;\n"
		"		case 7: return tc7;\n"
		"		case 8: return tc8;\n"
		"		case 9: return tc9;\n"
		"	}\n"
		"	return vec4(0., 0., 0., 1.);\n"
		"}\n\n";
	}

	if (device_props.supports_spirv_intrinsics &&
		!device_props.has_native_half_support &&
		device_props.shader_precision == gpu_preset_level::low)
	{
		OS <<
		"spirv_instruction(id = 116) float _builtin_f16_quantize(float x);\n"
		"spirv_instruction(id = 116) vec2 _builtin_f16_quantize(vec2 x);\n"
		"spirv_instruction(id = 116) vec4 _builtin_f16_quantize(vec4 x);\n\n";
	}

	insertMainStart(OS);
	OS << main << std::endl;

	if (const auto epilogue = main_epilogue.str(); !epilogue.empty())
	{
		OS << "	// Epilogue\n";
		OS << epilogue << std::endl;
	}
	insertMainEnd(OS);

	return OS.str();
}

bool FragmentProgramDecompiler::handle_sct_scb(u32 opcode)
{
	// Compliance notes based on HW tests:
	// DIV is IEEE compliant as is MUL, LG2, EX2. LG2 with negative input returns NaN as expected.
	// DIVSQ is not compliant. Result is 0 if numerator is 0 regardless of denominator
	// RSQ(0) and RCP(0) return INF as expected
	// RSQ ignores the sign of the inputs (Metro Last Light, GTA4)
	// SAT modifier flushes NaNs to 0
	// Some games that rely on broken DIVSQ behaviour include Dark Souls II and Super Puzzle Fighter II Turbo HD Remix

	// SRC probe for flag selectors
	const auto is_f16 = [](const auto& src) { return src.fp16 && src.reg_type == RSX_FP_REGISTER_TYPE_TEMP; };

	switch (opcode)
	{
	case RSX_FP_OPCODE_ADD: SetDst("($0 + $1)"); return true;
	case RSX_FP_OPCODE_DIV: SetDst("_builtin_div($0, $1.x)"); return true;
	case RSX_FP_OPCODE_DIVSQ:
		SetDst("_builtin_divsq($0, $1.x)");
		properties.has_divsq = true;
		return true;
	case RSX_FP_OPCODE_DP2: SetDst(getFunction(FUNCTION::DP2), OPFLAGS::op_extern); return true;
	case RSX_FP_OPCODE_DP3:
		SetDst(getFunction(dst.prec == RSX_FP_PRECISION_REAL && device_props.shader_precision == gpu_preset_level::ultra ? FUNCTION::DP3_PRECISE : FUNCTION::DP3), OPFLAGS::op_extern);
		return true;
	case RSX_FP_OPCODE_DP4: SetDst(getFunction(FUNCTION::DP4), OPFLAGS::op_extern); return true;
	case RSX_FP_OPCODE_DP2A: SetDst(getFunction(FUNCTION::DP2A), OPFLAGS::op_extern); return true;
	case RSX_FP_OPCODE_MAD: SetDst("fma($0, $1, $2)", OPFLAGS::src_cast_f32); return true;
	case RSX_FP_OPCODE_MAX: SetDst("max($0, $1)", OPFLAGS::src_cast_f32); return true;
	case RSX_FP_OPCODE_MIN: SetDst("min($0, $1)", OPFLAGS::src_cast_f32); return true;
	case RSX_FP_OPCODE_MOV: SetDst("$0"); return true;
	case RSX_FP_OPCODE_MUL: SetDst("($0 * $1)"); return true;
	case RSX_FP_OPCODE_RCP: SetDst("_builtin_rcp($0.x).xxxx"); return true;
	case RSX_FP_OPCODE_RSQ: SetDst("_builtin_rsq($0.x).xxxx"); return true;
	case RSX_FP_OPCODE_SEQ: SetDst("$Ty(" + compareFunction(COMPARE::SEQ, "$0", "$1") + ")", OPFLAGS::op_extern); return true;
	case RSX_FP_OPCODE_SFL: SetDst(getFunction(FUNCTION::SFL), OPFLAGS::skip_type_cast); return true;
	case RSX_FP_OPCODE_SGE: SetDst("$Ty(" + compareFunction(COMPARE::SGE, "$0", "$1") + ")", OPFLAGS::op_extern); return true;
	case RSX_FP_OPCODE_SGT: SetDst("$Ty(" + compareFunction(COMPARE::SGT, "$0", "$1") + ")", OPFLAGS::op_extern); return true;
	case RSX_FP_OPCODE_SLE: SetDst("$Ty(" + compareFunction(COMPARE::SLE, "$0", "$1") + ")", OPFLAGS::op_extern); return true;
	case RSX_FP_OPCODE_SLT: SetDst("$Ty(" + compareFunction(COMPARE::SLT, "$0", "$1") + ")", OPFLAGS::op_extern); return true;
	case RSX_FP_OPCODE_SNE: SetDst("$Ty(" + compareFunction(COMPARE::SNE, "$0", "$1") + ")", OPFLAGS::op_extern); return true;
	case RSX_FP_OPCODE_STR: SetDst(getFunction(FUNCTION::STR), OPFLAGS::skip_type_cast); return true;

	// SCB-only ops
	case RSX_FP_OPCODE_COS: SetDst("cos($0.xxxx)"); return true;
	case RSX_FP_OPCODE_DST: SetDst("$Ty(1.0, $0.y * $1.y, $0.z, $1.w)", OPFLAGS::op_extern); return true;
	case RSX_FP_OPCODE_REFL: SetDst(getFunction(FUNCTION::REFL), OPFLAGS::op_extern); return true;
	case RSX_FP_OPCODE_EX2: SetDst("exp2($0.xxxx)"); return true;
	case RSX_FP_OPCODE_FLR: SetDst("_builtin_floor($0)"); return true;
	case RSX_FP_OPCODE_FRC: SetDst(getFunction(FUNCTION::FRACT)); return true;
	case RSX_FP_OPCODE_LIT:
		SetDst("_builtin_lit($0)");
		properties.has_lit_op = true;
		return true;
	case RSX_FP_OPCODE_LIF:
		SetDst("_builtin_lif($0)");
		properties.has_lit_op = true;
		return true;
	case RSX_FP_OPCODE_LRP:
		SetDst("_builtin_lerp($2, $1, $0)",
			device_props.has_native_half_support && is_f16(src0) && is_f16(src1) && is_f16(src2)
				? OPFLAGS::skip_type_cast   // Output is guaranteed to produce f16v, skip the downcast
				: OPFLAGS::src_cast_f32);   // Mixed input, force upcast. Also implies type cast is needed since output is f32v
		return true;
	case RSX_FP_OPCODE_LG2: SetDst("_builtin_log2($0.x).xxxx"); return true;
	// Pack operations. See https://www.khronos.org/registry/OpenGL/extensions/NV/NV_fragment_program.txt
	// PK2 = PK2H (2 16-bit floats)
	// PK16 = PK2US (2 unsigned 16-bit scalars)
	// PK4 = PK4B (4 signed 8-bit scalars)
	// PKB = PK4UB (4 unsigned 8-bit scalars)
	// PK16/UP16 behavior confirmed by Saints Row: Gat out of Hell, ARGB8 -> X16Y16 conversion relies on this to render the wings
	case RSX_FP_OPCODE_PK2:
		// H sources already hold exact halves, only f32 inputs need the RSX conversion
		SetDst((src0.fp16 && src0.reg_type == RSX_FP_REGISTER_TYPE_TEMP)
			? "$float4(uintBitsToFloat(packHalf2x16($0.xy)))"
			: "$float4(uintBitsToFloat(packHalf2x16(clamp16($0).xy)))");
		return true;
	case RSX_FP_OPCODE_PK4: SetDst("$float4(uintBitsToFloat(packSnorm4x8($0)))"); return true;
	case RSX_FP_OPCODE_PK16: SetDst("$float4(uintBitsToFloat(packUnorm2x16($0.xy)))"); return true;
	case RSX_FP_OPCODE_PKG:
		// Should be similar to PKB but with gamma correction, see description of PK4UBG in khronos page
		properties.has_pkg = true;
		SetDst("_builtin_pkg($0)");
		return true;
	case RSX_FP_OPCODE_PKB: SetDst("$float4(uintBitsToFloat(packUnorm4x8($0)))"); return true;
	case RSX_FP_OPCODE_SIN: SetDst("sin($0.xxxx)"); return true;

	// Custom ISA extensions for 16-bit OR
	case RSX_FP_OPCODE_OR16_HI:
		SetDst("$float4(uintBitsToFloat((floatBitsToUint($0.x) & 0x0000ffff) | (packHalf2x16($1.xx) & 0xffff0000)))");
		return true;
	case RSX_FP_OPCODE_OR16_LO:
		SetDst("$float4(uintBitsToFloat((floatBitsToUint($0.x) & 0xffff0000) | (packHalf2x16($1.xx) & 0x0000ffff)))");
		return true;
	}
	return false;
}

bool FragmentProgramDecompiler::handle_tex_srb(u32 opcode)
{
	auto insert_texture_fetch = [this](FUNCTION base_func)
	{
		const auto type = m_prog.get_texture_dimension(dst.tex_num);
		const auto ref_mask = (1 << dst.tex_num);
		std::string swz_mask = "";

		auto func_id = base_func;

		if (m_prog.texture_state.shadow_textures & ref_mask)
		{
			properties.shadow_sampler_mask |= ref_mask;
			swz_mask = ".xxxx";

			func_id = (base_func == FUNCTION::TEXTURE_SAMPLE_PROJ_BASE) ? FUNCTION::TEXTURE_SAMPLE_SHADOW_PROJ_BASE : FUNCTION::TEXTURE_SAMPLE_SHADOW_BASE;
		}
		else
		{
			properties.common_access_sampler_mask |= ref_mask;
			if (m_prog.texture_state.redirected_textures & ref_mask)
			{
				properties.redirected_sampler_mask |= ref_mask;
				func_id = (base_func == FUNCTION::TEXTURE_SAMPLE_PROJ_BASE) ? FUNCTION::TEXTURE_SAMPLE_DEPTH_RGBA_PROJ_BASE : FUNCTION::TEXTURE_SAMPLE_DEPTH_RGBA_BASE;
			}
		}

		ensure(func_id <= FUNCTION::TEXTURE_SAMPLE_MAX_BASE_ENUM && func_id >= FUNCTION::TEXTURE_SAMPLE_BASE);

		if (!(m_prog.texture_state.multisampled_textures & ref_mask)) [[ likely ]]
		{
			// Clamp type to 3 types (1d, 2d, cube+3d) and offset into sampling redirection table
			const auto type_offset = (std::min(static_cast<int>(type), 2) + 1) * static_cast<int>(FUNCTION::TEXTURE_SAMPLE_BASE_ENUM_COUNT);
			func_id = static_cast<FUNCTION>(static_cast<int>(func_id) + type_offset);
		}
		else
		{
			// Map to multisample op
			ensure(type <= rsx::texture_dimension_extended::texture_dimension_2d);
			properties.multisampled_sampler_mask |= ref_mask;
			func_id = static_cast<FUNCTION>(static_cast<int>(func_id) - static_cast<int>(FUNCTION::TEXTURE_SAMPLE_BASE) + static_cast<int>(FUNCTION::TEXTURE_SAMPLE2DMS));
		}

		if (dst.exp_tex)
		{
			properties.has_exp_tex_op = true;
			AddCode("_enable_texture_expand($_i);");
		}

		// Shadow proj
		switch (func_id)
		{
		case FUNCTION::TEXTURE_SAMPLE1D_SHADOW_PROJ:
		case FUNCTION::TEXTURE_SAMPLE2D_SHADOW_PROJ:
		case FUNCTION::TEXTURE_SAMPLE2DMS_SHADOW_PROJ:
		case FUNCTION::TEXTURE_SAMPLE3D_SHADOW_PROJ:
			properties.has_texShadowProj = true;
			break;
		default:
			break;
		}

		SetDst(getFunction(func_id) + swz_mask);

		if (dst.exp_tex)
		{
			// Cleanup
			AddCode("_disable_texture_expand();");
		}
	};

	switch (opcode)
	{
	case RSX_FP_OPCODE_DDX: SetDst(getFunction(FUNCTION::DFDX)); return true;
	case RSX_FP_OPCODE_DDY: SetDst(getFunction(FUNCTION::DFDY)); return true;
	case RSX_FP_OPCODE_NRM: SetDst("_builtin_normalize($0.xyz).xyzz", OPFLAGS::src_cast_f32); return true;
	case RSX_FP_OPCODE_BEM: SetDst("$0.xyxy + $1.xxxx * $2.xzxz + $1.yyyy * $2.ywyw"); return true;
	case RSX_FP_OPCODE_TEXBEM:
	{
		//Untested, should be x2d followed by TEX
		AddX2d();
		AddCode(Format("x2d = $0.xyxy + $1.xxxx * $2.xzxz + $1.yyyy * $2.ywyw;", true));
		[[fallthrough]];
	}
	case RSX_FP_OPCODE_TEX:
	{
		AddTex();
		insert_texture_fetch(FUNCTION::TEXTURE_SAMPLE_BASE);
		return true;
	}
	case RSX_FP_OPCODE_TXPBEM:
	{
		// Untested, should be x2d followed by TXP
		AddX2d();
		AddCode(Format("x2d = $0.xyxy + $1.xxxx * $2.xzxz + $1.yyyy * $2.ywyw;", true));
		[[fallthrough]];
	}
	case RSX_FP_OPCODE_TXP:
	{
		AddTex();
		insert_texture_fetch(FUNCTION::TEXTURE_SAMPLE_PROJ_BASE);
		return true;
	}
	case RSX_FP_OPCODE_TXD:
	{
		AddTex();
		insert_texture_fetch(FUNCTION::TEXTURE_SAMPLE_GRAD_BASE);
		return true;
	}
	case RSX_FP_OPCODE_TXB:
	{
		AddTex();
		insert_texture_fetch(FUNCTION::TEXTURE_SAMPLE_BIAS_BASE);
		return true;
	}
	case RSX_FP_OPCODE_TXL:
	{
		AddTex();
		insert_texture_fetch(FUNCTION::TEXTURE_SAMPLE_LOD_BASE);
		return true;
	}
	// Unpack operations. See https://www.khronos.org/registry/OpenGL/extensions/NV/NV_fragment_program.txt
	// UP2 = UP2H (2 16-bit floats)
	// UP16 = UP2US (2 unsigned 16-bit scalars)
	// UP4 = UP4B (4 signed 8-bit scalars)
	// UPB = UP4UB (4 unsigned 8-bit scalars)
	// PK16/UP16 behavior confirmed by Saints Row: Gat out of Hell, ARGB8 -> X16Y16 conversion relies on this to render the wings
	case RSX_FP_OPCODE_UP2: SetDst("unpackHalf2x16(floatBitsToUint($0.x)).xyxy"); return true;
	case RSX_FP_OPCODE_UP4: SetDst("unpackSnorm4x8(floatBitsToUint($0.x))"); return true;
	case RSX_FP_OPCODE_UP16: SetDst("unpackUnorm2x16(floatBitsToUint($0.x)).xyxy"); return true;
	case RSX_FP_OPCODE_UPG:
		// Same as UPB with gamma correction
		properties.has_upg = true;
		SetDst("_builtin_upg($0.x)");
		return true;
	case RSX_FP_OPCODE_UPB: SetDst("(unpackUnorm4x8(floatBitsToUint($0.x)))"); return true;
	}
	return false;
}

std::string FragmentProgramDecompiler::Decompile()
{
	auto graph = deconstruct_fragment_program(m_prog);
	m_is_valid_ucode = true;

	if (!graph.blocks.empty())
	{
		// The RSX CFG is missing the output block. We inject a fake tail block that ingests the ROP outputs.
		BasicBlock* rop_block = nullptr;
		BasicBlock* tail_block = &graph.blocks.back();
		if (tail_block->instructions.empty())
		{
			// Merge block. Use this directly
			rop_block = tail_block;
		}
		else
		{
			graph.blocks.push_back({});
			rop_block = &graph.blocks.back();

			tail_block->insert_succ(rop_block);
			rop_block->insert_pred(tail_block);
		}

		// First, run the block annotation pass. ROP block does not require this, only native code does.
		FP::RegisterAnnotationPass annotation_pass{ m_prog, { .skip_delay_slots = true } };
		m_is_valid_ucode = m_is_valid_ucode && annotation_pass.run(graph);

		// NOTE: Annotation pass will rebuild block inputs, so we need to add the ROP inputs after it has run.
		const auto rop_inputs = get_fragment_program_output_set(m_prog.ctrl, m_prog.mrt_buffers_count);
		rop_block->input_list.insert(rop_block->input_list.end(), rop_inputs.begin(), rop_inputs.end());

		FP::RegisterDependencyPass dependency_pass{};
		m_is_valid_ucode = m_is_valid_ucode && dependency_pass.run(graph);
	}

	m_size = 0;
	m_location = 0;
	m_loop_count = 0;
	m_code_level = 1;
	m_constant_offsets.clear();

	// For GLSL scope wind/unwind. We store the min scope depth and loop count for each block and "unwind" to it.
	// This should recover information lost when multiple nodes converge on a single merge node or even skip a merge node as is the case with "ELSE" nodes.
	std::unordered_map<const BasicBlock*, std::pair<int, u32>> block_data;

	auto push_block_info = [&](const BasicBlock* block)
	{
		u32 loop = m_loop_count;
		int level = m_code_level;

		auto found = block_data.find(block);
		if (found != block_data.end())
		{
			level = std::min(level, found->second.first);
			loop = std::min(loop, found->second.second);
		}

		block_data[block] = { level, loop };
	};

	auto emit_block = [&](const std::vector<Instruction>& instructions)
	{
		for (auto& inst : instructions)
		{
			m_instruction = &inst;
			dst.HEX = inst.bytecode[0];
			src0.HEX = inst.bytecode[1];
			src1.HEX = inst.bytecode[2];
			src2.HEX = inst.bytecode[3];

			ensure(handle_tex_srb(inst.opcode) || handle_sct_scb(inst.opcode), "Unsupported operation");
		}
	};

	for (const auto &block : graph.blocks)
	{
		auto found = block_data.find(&block);
		if (found != block_data.end())
		{
			const auto [level, loop] = found->second;
			for (int i = m_code_level; i > level; i--)
			{
				m_code_level--;
				AddCode("}");
			}

			m_loop_count = loop;
		}

		if (!block.pred.empty())
		{
			// Predecessors are always sorted closest last.
			// This gives some adjacency info and tells us how the previous block connects to this one.
			const auto& pred = block.pred.back();
			switch (pred.type)
			{
			case EdgeType::LOOP:
				m_loop_count++;
				[[ fallthrough ]];
			case EdgeType::IF:
				AddCode("{");
				m_code_level++;
				break;
			case EdgeType::ELSE:
				AddCode("else");
				AddCode("{");
				m_code_level++;
				break;
			case EdgeType::ENDIF:
			case EdgeType::ENDLOOP:
				// Pure merge block?
				break;
			case EdgeType::NONE:
				ensure(block.instructions.empty());
				break;
			default:
				fmt::throw_exception("Unhandled edge type %d", static_cast<int>(pred.type));
				break;
			}
		}

		if (!block.prologue.empty())
		{
			AddCode("// Prologue");
			emit_block(block.prologue);
		}

		const bool early_epilogue =
			!block.epilogue.empty() &&
			!block.succ.empty() &&
			(block.succ.front().type == EdgeType::IF || block.succ.front().type == EdgeType::LOOP);

		auto sext8 = [](u32 value) { return static_cast<s32>(value << 24u) >> 24; };

		for (const auto& inst : block.instructions)
		{
			if (early_epilogue && &inst == &block.instructions.back())
			{
				AddCode("// Epilogue");
				emit_block(block.epilogue);
			}

			m_instruction = &inst;

			dst.HEX = inst.bytecode[0];
			src0.HEX = inst.bytecode[1];
			src1.HEX = inst.bytecode[2];
			src2.HEX = inst.bytecode[3];

			opflags = 0;

			auto SIP = [&]()
			{
				switch (m_instruction->opcode)
				{
				case RSX_FP_OPCODE_BRK:
					if (m_loop_count) AddFlowOp("break");
					else rsx_log.error("BRK opcode found outside of a loop");
					break;
				case RSX_FP_OPCODE_CAL:
					rsx_log.error("Unimplemented SIP instruction: CAL");
					break;
				case RSX_FP_OPCODE_FENCT:
					AddCode("// FENCT");
					break;
				case RSX_FP_OPCODE_FENCB:
					AddCode("// FENCB");
					break;
				case RSX_FP_OPCODE_IFE:
					AddCode("if($cond)");
					break;
				case RSX_FP_OPCODE_LOOP:
				case RSX_FP_OPCODE_REP:
					AddCode(
						fmt::format("$ifcond for(int i%u = 0; i%u < %u; i%u++) // %s { %u, %d }",
							m_loop_count,
							m_loop_count, src1.rep_count,
							m_loop_count,
							FP::get_opcode_name(static_cast<FP_opcode>(m_instruction->opcode)),
							src1.init_counter,
							sext8(src1.increment))
					);
					break;
				case RSX_FP_OPCODE_RET:
					AddFlowOp("return");
					break;

				default:
					return false;
				}

				return true;
			};

			switch (m_instruction->opcode)
			{
			case RSX_FP_OPCODE_NOP:
				break;
			case RSX_FP_OPCODE_KIL:
				properties.has_discard_op = true;
				AddFlowOp("_kill()");
				break;
			default:
				if (SIP()) break;
				if (handle_tex_srb(m_instruction->opcode)) break;
				if (handle_sct_scb(m_instruction->opcode)) break;
				rsx_log.error("Unknown/illegal instruction: 0x%x", m_instruction->opcode);
				break;
			}

			m_size += m_instruction->length * 4;
			if (dst.end) break;
		}

		if (!early_epilogue && !block.epilogue.empty())
		{
			AddCode("// Epilogue");
			emit_block(block.epilogue);
		}

		for (auto& succ : block.succ)
		{
			switch (succ.type)
			{
			case EdgeType::ENDIF:
			case EdgeType::ENDLOOP:
			case EdgeType::ELSE:
				push_block_info(succ.to);
				break;
			default:
				break;
			}
		}
	}

	ensure(m_code_level == 1);

	// flush m_code_level
	m_code_level = 1;
	std::string m_shader = BuildCode();
	main.clear();
	//	m_parr.params.clear();
	return m_shader;
}
