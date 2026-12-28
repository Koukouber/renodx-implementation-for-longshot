"""Makes this mod's two .spvasm sources from Longshot's own SPIR-V (dumped from its renderer as it creates the shader
modules; their names carry the CRC32 of that SPIR-V). These two programs differ from the ones zelda-oot-oz was written
against, so its working-space edits are applied to Longshot's translation instead:

  to2020 <in.spv> <out.comp.spvasm>  every RGBA OpImageFetch result goes from BT.709 to BT.2020
                                     (aa_prepare_0x8B59FC8F: the edge analysis reads the scene in the AA's basis,
                                     CustomAaWorkingRgb) -> aa_prepare_0x526B5218.comp.spvasm
  to709  <in.spv> <out.comp.spvasm>  every OpImageWrite texel goes from BT.2020 back to signed BT.709, unclamped
                                     (reconstruction.slangi CustomReconstructionStore, Native)
                                     -> reconstruction_0xB3A6267C.comp.spvasm

Like zelda-oot-oz, both convert only while the tonemapper is not Vanilla: the first float of the addon's settings
buffer, whose device address is specialization constants 112 (low) and 113 (high) (shared.h, RENODX_ZELDA_LONGSHOT).
The matrices are RenoDX's (src/shaders/color/rgb.hlsl). Needs spirv-dis and spirv-as (SPIRV-Tools) on PATH.
"""
import re
import subprocess
import sys

BT709_TO_XYZ = [[0.4123907993, 0.3575843394, 0.1804807884],
                [0.2126390059, 0.7151686788, 0.0721923154],
                [0.0193308187, 0.1191947798, 0.9505321522]]
XYZ_TO_BT709 = [[3.2409699419, -1.5373831776, -0.4986107603],
                [-0.9692436363, 1.8759675015, 0.0415550574],
                [0.0556300797, -0.2039769589, 1.0569715142]]
BT2020_TO_XYZ = [[0.6369580483, 0.1446169036, 0.1688809752],
                 [0.2627002120, 0.6779980715, 0.0593017165],
                 [0.0000000000, 0.0280726930, 1.0609850577]]
XYZ_TO_BT2020 = [[1.7166511880, -0.3556707838, -0.2533662814],
                 [-0.6666843518, 1.6164812366, 0.0157685458],
                 [0.0176398574, -0.0427706133, 0.9421031212]]


def multiply(a, b):
    return [[sum(a[r][k] * b[k][c] for k in range(3)) for c in range(3)] for r in range(3)]


def main():
    mode, source, destination = sys.argv[1:4]
    assert mode in ('to2020', 'to709'), mode
    matrix = (multiply(XYZ_TO_BT2020, BT709_TO_XYZ) if mode == 'to2020' else multiply(XYZ_TO_BT709, BT2020_TO_XYZ))
    text = subprocess.run(['spirv-dis', '--raw-id', '--no-header', source], capture_output=True, text=True,
                          check=True).stdout
    lines = text.splitlines()
    next_id = max(int(x) for x in re.findall(r'%(\d+)', text)) + 1

    def fresh():
        nonlocal next_id
        next_id += 1
        return '%' + str(next_id - 1)

    definitions = {}
    for line in lines:
        match = re.match(r'\s*(%\d+) = (Op\w+)(.*)', line)
        if match:
            definitions[match.group(1)] = (match.group(2), match.group(3).split())

    def find_type(opcode, operands):
        return next((k for k, (op, a) in definitions.items() if op == opcode and a == operands), None)

    new_globals = []

    def type_or_new(opcode, operands):
        found = find_type(opcode, operands)
        if found:
            return found
        made = fresh()
        new_globals.append('%s = %s %s' % (made, opcode, ' '.join(operands)))
        return made

    f32 = find_type('OpTypeFloat', ['32'])
    v4 = find_type('OpTypeVector', [f32, '4'])
    assert f32 and v4, 'no float or vec4 type'
    v3 = type_or_new('OpTypeVector', [f32, '3'])
    u32 = type_or_new('OpTypeInt', ['32', '0'])
    u64 = type_or_new('OpTypeInt', ['64', '0'])
    boolean = type_or_new('OpTypeBool', [])
    float_pointer = fresh()
    new_globals.append('%s = OpTypePointer PhysicalStorageBuffer %s' % (float_pointer, f32))
    rows = []
    for r in range(3):
        components = []
        for c in range(3):
            component = fresh()
            new_globals.append('%s = OpConstant %s %r' % (component, f32, float('%.9g' % matrix[r][c])))
            components.append(component)
        rows.append(fresh())
        new_globals.append('%s = OpConstantComposite %s %s' % (rows[-1], v3, ' '.join(components)))
    shift, zero, address_lo, address_hi = fresh(), fresh(), fresh(), fresh()
    new_globals.append('%s = OpConstant %s 32' % (shift, u64))
    new_globals.append('%s = OpConstant %s 0' % (zero, f32))
    new_globals.append('%s = OpSpecConstant %s 0' % (address_lo, u32))
    new_globals.append('%s = OpSpecConstant %s 0' % (address_hi, u32))

    def convert(value):
        """Lines giving value (a vec4) with its RGB through the matrix while the tonemapper is not Vanilla; the result id"""
        rgb, alpha, converted = fresh(), fresh(), fresh()
        out = ['%s = OpVectorShuffle %s %s %s 0 1 2' % (rgb, v3, value, value)]
        dots = []
        for row in rows:
            dots.append(fresh())
            out.append('%s = OpDot %s %s %s' % (dots[-1], f32, row, rgb))
        out.append('%s = OpCompositeExtract %s %s 3' % (alpha, f32, value))
        out.append('%s = OpCompositeConstruct %s %s %s' % (converted, v4, ' '.join(dots), alpha))
        lo, hi, high_part, address, pointer, tonemapper, vanilla, chosen = (fresh() for _ in range(8))
        out.append('%s = OpUConvert %s %s' % (lo, u64, address_lo))
        out.append('%s = OpUConvert %s %s' % (hi, u64, address_hi))
        out.append('%s = OpShiftLeftLogical %s %s %s' % (high_part, u64, hi, shift))
        out.append('%s = OpBitwiseOr %s %s %s' % (address, u64, high_part, lo))
        out.append('%s = OpConvertUToPtr %s %s' % (pointer, float_pointer, address))
        out.append('%s = OpLoad %s %s Aligned 4' % (tonemapper, f32, pointer))
        out.append('%s = OpFOrdEqual %s %s %s' % (vanilla, boolean, tonemapper, zero))
        out.append('%s = OpSelect %s %s %s %s' % (chosen, v4, vanilla, value, converted))
        return out, chosen

    # (capabilities first, the address space for the settings buffer, the spec ids among the annotations)
    lines = ['OpCapability PhysicalStorageBufferAddresses', 'OpCapability Int64'] + [
        line.replace('OpMemoryModel Logical ', 'OpMemoryModel PhysicalStorageBuffer64 ') for line in lines]
    first_type = next(i for i, line in enumerate(lines) if re.search(r'= OpType', line))
    lines[first_type:first_type] = ['OpDecorate %s SpecId 112' % address_lo, 'OpDecorate %s SpecId 113' % address_hi]
    first_function = next(i for i, line in enumerate(lines) if re.search(r'\bOpFunction\b', line))

    result = []
    count = 0
    renamed = {}
    for i, line in enumerate(lines):
        if i == first_function:
            result.extend(new_globals)
        if mode == 'to2020':
            # (a converted fetch's uses take the converted value: the fetch dominates them)
            for old, new in renamed.items():
                if old in line and not re.match(r'\s*' + re.escape(old) + ' =', line):
                    line = re.sub(re.escape(old) + r'\b', new, line)
            result.append(line)
            match = re.match(r'\s*(%\d+) = OpImageFetch (%\d+) ', line)
            if match and match.group(2) == v4:
                converted_lines, converted = convert(match.group(1))
                result.extend(converted_lines)
                renamed[match.group(1)] = converted
                count += 1
            continue
        match = re.match(r'(\s*)OpImageWrite (%\d+) (%\d+) (%\d+)(.*)', line)
        if match:
            converted_lines, converted = convert(match.group(4))
            result.extend(converted_lines)
            line = '%sOpImageWrite %s %s %s%s' % (match.group(1), match.group(2), match.group(3), converted, match.group(5))
            count += 1
        result.append(line)
    with open(destination, 'w', newline='\n') as out:
        out.write('\n'.join(result) + '\n')
    print('%s: %d %s converted' % (destination, count, 'fetches' if mode == 'to2020' else 'stores'))


main()
