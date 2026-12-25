// SPDX-License-Identifier: GPL-2.0-or-later
//! Libraries, functions and argument encoders: the translator's `Library` and `Function`, with what
//! `MTLFunction` was made with (constant values, specialized name, options), and an argument
//! encoder written over the translator's argument-buffer layout, as the runtime has none.

use crate::core::{XBuffer, XComputePipeline, XDevice, XRenderPipeline, XSampler, XTexture};
use crate::{boxed, copy_str, cstr_opt, get, get_mut, guard, raw_enum, release};
use metal2vulkan::bind::{ArgumentBufferLayout, ArgumentLayoutError, ArgumentType, ARGUMENT_HANDLE_BYTES};
use metal2vulkan::library::{
    Function, FunctionConstantValue, FunctionConstantValues, FunctionStage, Library, LibraryType,
};
use metal2vulkan::metal::{DataType, FunctionOptions};
use metal2vulkan::pipeline::{FunctionDescriptor, LinkedFunction, LinkedFunctions};
use metal2vulkan::Budget;
use std::ffi::{c_char, c_void};
use std::sync::Arc;

/// `Xm2vLibrary`: a parsed metallib. It holds nothing of a device: the translator's libraries are
/// plain data.
pub struct XLibrary(Library);

/// `Xm2vFunction`: the translator's function and what it was made with, which a pipeline stage
/// compiles and links it with.
pub struct XFunction {
    function: Function,
    constants: FunctionConstantValues,
    /// Made with constant values or by descriptor (`newFunctionWithName:constantValues:`,
    /// `newFunctionWithDescriptor:`), as against `newFunctionWithName:`.
    specialized: bool,
    specialized_name: Option<String>,
    options: FunctionOptions,
}

impl XFunction {
    fn plain(function: Function) -> XFunction {
        XFunction {
            function,
            constants: FunctionConstantValues::defaults(),
            specialized: false,
            specialized_name: None,
            options: FunctionOptions::NONE,
        }
    }

    /// The function as a pipeline stage compiles it, linking `linked`.
    pub(crate) fn stage(&self, linked: LinkedFunctions) -> FunctionDescriptor {
        let mut d = FunctionDescriptor::new(self.function.clone())
            .with_specialized(self.specialized)
            .with_linked(linked);
        d.constants = self.constants.clone();
        d
    }

    /// The function as a stage links it: under its specialized name, specialized as made, and
    /// precompiled where made with `MTLFunctionOptionCompileToBinary`.
    fn linked(&self) -> LinkedFunction {
        let mut l = LinkedFunction::new(self.function.clone())
            .with_constants(self.constants.clone())
            .with_specialized(self.specialized)
            .with_precompiled(self.options.contains(FunctionOptions::COMPILE_TO_BINARY));
        l.specialized_name = self.specialized_name.clone();
        l
    }
}

/// `MTLLinkedFunctions` of `functions` and `privateFunctions`, each a C array of `count` handles.
pub(crate) fn linked_functions(
    public_fns: *const *mut XFunction,
    public_count: u32,
    private_fns: *const *mut XFunction,
    private_count: u32,
) -> Result<LinkedFunctions, String> {
    let mut linked = LinkedFunctions::new();
    for f in handles(public_fns, public_count, "linked functions")? {
        linked = linked.with_function(f.linked());
    }
    for f in handles(private_fns, private_count, "private linked functions")? {
        linked = linked.with_private_function(f.linked());
    }
    Ok(linked)
}

fn handles<'a>(list: *const *mut XFunction, count: u32, what: &str) -> Result<Vec<&'a XFunction>, String> {
    if count == 0 {
        return Ok(Vec::new());
    }
    if list.is_null() {
        return Err(format!("{what}: {count} listed and no array"));
    }
    let slice = unsafe { std::slice::from_raw_parts(list, count as usize) };
    slice.iter().enumerate().map(|(i, &f)| get(f).map_err(|_| format!("{what}: entry {i} is null"))).collect()
}

/* ---- Libraries ---- */

/// `newLibraryWithData:`: a metallib alone, as Metal takes it (bare AIR is refused, as Metal refuses
/// it).
#[no_mangle]
pub extern "C" fn xm2v_library_new_with_data(dev: *mut XDevice, bytes: *const c_void, len: usize) -> *mut XLibrary {
    guard(std::ptr::null_mut(), || {
        get(dev)?;
        if bytes.is_null() || len == 0 {
            return Err("empty library data".into());
        }
        let slice = unsafe { std::slice::from_raw_parts(bytes.cast::<u8>(), len) };
        let lib = Library::from_metallib(slice).map_err(|e| format!("library: {e:?}"))?;
        Ok(boxed(XLibrary(lib)))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_library_release(lib: *mut XLibrary) {
    release(lib);
}

/// `functionNames`: a Core Image kernel library's extern functions are not among them, as Metal
/// leaves them out.
fn function_names(lib: &Library) -> Vec<&str> {
    lib.functions().filter(|f| f.stage != FunctionStage::Extern).map(|f| f.name).collect()
}

/// `externFunctionNames` (Metal's private call): a Core Image kernel library's extern functions, in
/// the reverse of table order, as the old runtime answered (Metal's own order is not the table's).
fn extern_function_names(lib: &Library) -> Vec<&str> {
    let mut names: Vec<&str> =
        lib.functions().filter(|f| f.stage == FunctionStage::Extern).map(|f| f.name).collect();
    names.reverse();
    names
}

#[no_mangle]
pub extern "C" fn xm2v_library_function_count(lib: *const XLibrary) -> usize {
    guard(0, || Ok(function_names(&get(lib)?.0).len()))
}

#[no_mangle]
pub extern "C" fn xm2v_library_function_name_at(
    lib: *const XLibrary,
    index: usize,
    out: *mut c_char,
    size: usize,
) -> usize {
    guard(0, || {
        let names = function_names(&get(lib)?.0);
        let name = names.get(index).ok_or_else(|| format!("function index {index} out of bounds"))?;
        Ok(copy_str(name, out, size))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_library_extern_function_count(lib: *const XLibrary) -> usize {
    guard(0, || Ok(extern_function_names(&get(lib)?.0).len()))
}

#[no_mangle]
pub extern "C" fn xm2v_library_extern_function_name_at(
    lib: *const XLibrary,
    index: usize,
    out: *mut c_char,
    size: usize,
) -> usize {
    guard(0, || {
        let names = extern_function_names(&get(lib)?.0);
        let name = names.get(index).ok_or_else(|| format!("extern function index {index} out of bounds"))?;
        Ok(copy_str(name, out, size))
    })
}

/* ---- Functions ---- */

/// `Xm2vConstant`: one `MTLFunctionConstantValues` entry, by name where `name` is set, else by
/// index.
#[repr(C)]
pub struct Xm2vConstant {
    pub data_type: u64,
    pub index: u32,
    pub name: *const c_char,
    pub bytes: *const c_void,
    pub length: usize,
}

fn constant_values(constants: *const Xm2vConstant, count: u32) -> Result<FunctionConstantValues, String> {
    let mut values = FunctionConstantValues::defaults();
    if count == 0 {
        return Ok(values);
    }
    if constants.is_null() {
        return Err(format!("{count} constants listed and no array"));
    }
    for c in unsafe { std::slice::from_raw_parts(constants, count as usize) } {
        let ty: DataType = raw_enum(c.data_type, "MTLDataType")?;
        let bytes = if c.bytes.is_null() || c.length == 0 {
            Vec::new()
        } else {
            unsafe { std::slice::from_raw_parts(c.bytes.cast::<u8>(), c.length) }.to_vec()
        };
        let value = FunctionConstantValue::new(ty, bytes);
        values = match cstr_opt(c.name) {
            Some(name) => values.with_name(name, value),
            None => values.with_index(c.index, value),
        };
    }
    Ok(values)
}

/// The function named `name`. A dynamic library's names are refused: Metal stops at an assertion
/// for each, its functions being no stage.
fn function(lib: *const XLibrary, name: *const c_char) -> Result<(Function, String), String> {
    let lib = &get(lib)?.0;
    let name = cstr_opt(name).ok_or("empty function name")?;
    if lib.library_type() == LibraryType::Dynamic {
        return Err(format!("function {name}: a dynamic library's functions make no stage"));
    }
    let f = lib.function(&name).map_err(|e| format!("function {name}: {e:?}"))?;
    Ok((f, name))
}

#[no_mangle]
pub extern "C" fn xm2v_library_new_function(lib: *mut XLibrary, name: *const c_char) -> *mut XFunction {
    guard(std::ptr::null_mut(), || Ok(boxed(XFunction::plain(function(lib, name)?.0))))
}

/// `newExternFunctionWithName:`, which Metal answers as `newFunctionWithName:` for any library.
#[no_mangle]
pub extern "C" fn xm2v_library_new_extern_function(lib: *mut XLibrary, name: *const c_char) -> *mut XFunction {
    xm2v_library_new_function(lib, name)
}

#[no_mangle]
pub extern "C" fn xm2v_library_new_function_specialized(
    lib: *mut XLibrary,
    name: *const c_char,
    constants: *const Xm2vConstant,
    count: u32,
) -> *mut XFunction {
    guard(std::ptr::null_mut(), || {
        let (f, _) = function(lib, name)?;
        Ok(boxed(XFunction { constants: constant_values(constants, count)?, specialized: true, ..XFunction::plain(f) }))
    })
}

/// The bytes of a function constant of `MTLDataType` `raw`: the scalar and vector types a function
/// constant takes; 0 for any other.
fn constant_bytes(raw: u32) -> usize {
    let raw = raw as usize;
    match raw {
        3..=6 => (raw - 2) * 4,       // float .. float4
        16..=19 => (raw - 15) * 2,    // half .. half4
        29..=32 => (raw - 28) * 4,    // int .. int4
        33..=36 => (raw - 32) * 4,    // uint .. uint4
        37..=40 => (raw - 36) * 2,    // short .. short4
        41..=44 => (raw - 40) * 2,    // ushort .. ushort4
        45..=48 => raw - 44,          // char .. char4
        49..=52 => raw - 48,          // uchar .. uchar4
        53..=56 => raw - 52,          // bool .. bool4
        81..=84 => (raw - 80) * 8,    // long .. long4
        85..=88 => (raw - 84) * 8,    // ulong .. ulong4
        121..=124 => (raw - 120) * 2, // bfloat .. bfloat4
        _ => 0,
    }
}

/// Every constant `f` declares that `values` gives none, at zero: for programs that leave a
/// constant unset that Metal reads as false (the plugin's retry of a failed render pipeline).
fn fill_zero_rest(f: &Function, name: &str, values: &mut FunctionConstantValues) -> Result<(), String> {
    let declared = f.function_constants_dictionary().map_err(|e| format!("function constants of {name}: {e:?}"))?;
    for (key, constant) in declared {
        if values.by_name.contains_key(&key) || values.by_index.contains_key(&constant.index()) {
            continue;
        }
        let ty = constant.data_type();
        let size = constant_bytes(ty.as_raw());
        if size > 0 {
            values.by_index.insert(constant.index(), FunctionConstantValue::new(ty, vec![0u8; size]));
        }
    }
    Ok(())
}

#[no_mangle]
pub extern "C" fn xm2v_library_new_function_specialized_zero_rest(
    lib: *mut XLibrary,
    name: *const c_char,
    constants: *const Xm2vConstant,
    count: u32,
) -> *mut XFunction {
    guard(std::ptr::null_mut(), || {
        let (f, name) = function(lib, name)?;
        let mut values = constant_values(constants, count)?;
        fill_zero_rest(&f, &name, &mut values)?;
        Ok(boxed(XFunction { constants: values, specialized: true, ..XFunction::plain(f) }))
    })
}

/// `newFunctionWithDescriptor:`: specialized, with constant values or without, as Metal links what
/// it makes; its options kept for linking (`COMPILE_TO_BINARY`).
#[no_mangle]
pub extern "C" fn xm2v_library_new_function_with_descriptor(
    lib: *mut XLibrary,
    name: *const c_char,
    specialized_name: *const c_char,
    constants: *const Xm2vConstant,
    count: u32,
    options: u64,
) -> *mut XFunction {
    guard(std::ptr::null_mut(), || {
        let (f, _) = function(lib, name)?;
        Ok(boxed(XFunction {
            constants: constant_values(constants, count)?,
            specialized: true,
            specialized_name: cstr_opt(specialized_name),
            options: raw_enum(options, "MTLFunctionOptions")?,
            ..XFunction::plain(f)
        }))
    })
}

#[no_mangle]
pub extern "C" fn xm2v_function_release(f: *mut XFunction) {
    release(f);
}

/// `functionType` (`MTLFunctionType`), as the library states it.
#[no_mangle]
pub extern "C" fn xm2v_function_type(f: *const XFunction) -> u32 {
    guard(0, || {
        let props = get(f)?.function.properties(&Budget::standard()).map_err(|e| format!("function type: {e:?}"))?;
        Ok(props.function_type().as_raw())
    })
}

/// `newArgumentEncoderWithBufferIndex:`, over the layout of the argument buffer the function takes
/// at `buffer_index` with the constant values it was made with.
#[no_mangle]
pub extern "C" fn xm2v_function_new_argument_encoder(f: *mut XFunction, buffer_index: u32) -> *mut XArgumentEncoder {
    guard(std::ptr::null_mut(), || {
        let f = get(f)?;
        let layout = f
            .function
            .argument_buffer_layout(buffer_index, &f.constants, &Budget::standard())
            .map_err(|e| match e {
                ArgumentLayoutError::NoArgumentBuffer { index } => format!("buffer {index} is no argument buffer"),
                e => format!("argument encoder of buffer {buffer_index}: {e:?}"),
            })?;
        Ok(boxed(XArgumentEncoder { layout: Arc::new(layout), target: None }))
    })
}

/* ---- Argument encoders ---- */

/// `Xm2vArgumentEncoder`: writes an argument buffer's arguments where the translator's layout puts
/// them, each the 8 bytes a program could write itself (a buffer's address plus offset, or a
/// resource ID), so encoded and hand-written argument buffers read alike. It makes nothing
/// resident: the program's `useResource:` does, as on Metal.
pub struct XArgumentEncoder {
    layout: Arc<ArgumentBufferLayout>,
    /// The argument buffer, and the offset of the arguments in it.
    target: Option<(XBuffer, u64)>,
}

/// Where an argument lands: its type, its offset from the arguments' start and its size, with the
/// layout of the argument buffer a pointer member points to.
struct Place {
    ty: ArgumentType,
    offset: u64,
    size: u64,
    nested: Option<Arc<ArgumentBufferLayout>>,
}

/// Argument `index` of `layout` (its byte 0 at `base`): in the last member whose indices hold it,
/// inside a struct member's element as that element's layout says (the translator's layout rules;
/// its own lookup is not public).
fn place(layout: &ArgumentBufferLayout, index: u32, base: u64) -> Option<Place> {
    layout.members.iter().rev().find_map(|m| {
        let rel = index.checked_sub(m.id)?;
        let per = m.ids_per_element.max(1);
        let element = rel / per;
        if element >= m.count {
            return None;
        }
        let offset = base.checked_add(m.offset)?.checked_add(m.stride.checked_mul(u64::from(element))?)?;
        match m.ty {
            ArgumentType::Struct => place(m.layout.as_ref()?, rel % per, offset),
            ty => Some(Place { ty, offset, size: m.size, nested: m.layout.clone() }),
        }
    })
}

impl XArgumentEncoder {
    /// `setArgumentBuffer:startOffset:arrayElement:`: refused for a buffer without contents (Private)
    /// or one the encoded length at that place passes, as Metal's validation refuses them.
    fn set_target(&mut self, buf: *mut XBuffer, start: u64, element: u64) -> Result<bool, String> {
        let Some(b) = (unsafe { buf.as_ref() }) else {
            self.target = None;
            return Ok(true);
        };
        if b.buf().contents().is_none() {
            return Err("argument buffer: a Private buffer has no contents to encode into".into());
        }
        let len = self.layout.encoded_length;
        let at = element.checked_mul(len).and_then(|o| o.checked_add(start));
        match at.and_then(|o| o.checked_add(len).map(|end| (o, end))) {
            Some((at, end)) if end <= b.buf().length() => {
                self.target = Some((b.clone(), at));
                Ok(true)
            }
            _ => Err(format!(
                "argument buffer: element {element} from {start}, {len} bytes each, passes the buffer's {}",
                b.buf().length()
            )),
        }
    }

    /// The arguments' start in the argument buffer's mapping, the buffer, and the start's offset.
    fn mapped(&self) -> Result<(*mut u8, &XBuffer, u64), String> {
        let (b, at) = self.target.as_ref().ok_or("no argument buffer set")?;
        let contents = b.buf().contents().ok_or("the argument buffer lost its contents")?;
        // `set_target` checked `at + encoded_length` against the buffer's length.
        Ok((unsafe { contents.as_ptr().add(*at as usize) }, b, *at))
    }

    /// Where argument `index` of type `ty` is written. An index no argument has is written at the
    /// arguments' offset 0 where 8 bytes fit in the buffer there, as plain Metal writes it (the old
    /// runtime's measured answer); an argument of another type is refused, as Metal's validation
    /// refuses it.
    fn offset(&self, index: u32, ty: ArgumentType, buf: &XBuffer, at: u64) -> Result<u64, String> {
        let Some(p) = place(&self.layout, index, 0) else {
            if at.checked_add(ARGUMENT_HANDLE_BYTES).is_some_and(|end| end <= buf.buf().length()) {
                return Ok(0);
            }
            return Err(format!("no argument at index {index}"));
        };
        if p.ty != ty {
            return Err(format!("argument {index} is a {:?}, not a {ty:?}", p.ty));
        }
        match p.offset.checked_add(ARGUMENT_HANDLE_BYTES) {
            Some(end) if end <= self.layout.encoded_length && p.size >= ARGUMENT_HANDLE_BYTES => Ok(p.offset),
            _ => Err(format!(
                "argument {index} at {} of {} bytes does not hold 8 inside the layout's {}",
                p.offset, p.size, self.layout.encoded_length
            )),
        }
    }

    fn write(&self, index: u32, ty: ArgumentType, word: u64) -> Result<bool, String> {
        let (base, buf, at) = self.mapped()?;
        let offset = self.offset(index, ty, buf, at)?;
        let bytes = word.to_le_bytes();
        // SAFETY: `offset + 8` lies inside the encoded length, or inside the buffer at offset 0
        // (`offset`), and the encoded length inside the buffer (`set_target`). A command reading
        // the bytes meanwhile races, as on Metal.
        unsafe { std::ptr::copy_nonoverlapping(bytes.as_ptr(), base.add(offset as usize), bytes.len()) };
        Ok(true)
    }
}

#[no_mangle]
pub extern "C" fn xm2v_argument_encoder_release(enc: *mut XArgumentEncoder) {
    release(enc);
}

#[no_mangle]
pub extern "C" fn xm2v_argument_encoder_encoded_length(enc: *const XArgumentEncoder) -> u64 {
    guard(0, || Ok(get(enc)?.layout.encoded_length))
}

#[no_mangle]
pub extern "C" fn xm2v_argument_encoder_alignment(enc: *const XArgumentEncoder) -> u64 {
    guard(1, || Ok(get(enc)?.layout.alignment))
}

#[no_mangle]
pub extern "C" fn xm2v_argument_encoder_set_argument_buffer(
    enc: *mut XArgumentEncoder,
    buf: *mut XBuffer,
    offset: u64,
) -> bool {
    guard(false, || get_mut(enc)?.set_target(buf, offset, 0))
}

#[no_mangle]
pub extern "C" fn xm2v_argument_encoder_set_argument_buffer_array_element(
    enc: *mut XArgumentEncoder,
    buf: *mut XBuffer,
    start_offset: u64,
    array_element: u64,
) -> bool {
    guard(false, || get_mut(enc)?.set_target(buf, start_offset, array_element))
}

/// `setBuffer:offset:atIndex:`: the buffer's address plus `offset`; no buffer writes 0.
#[no_mangle]
pub extern "C" fn xm2v_argument_encoder_set_buffer(
    enc: *const XArgumentEncoder,
    buf: *mut XBuffer,
    offset: u64,
    index: u32,
) -> bool {
    guard(false, || {
        let word = match unsafe { buf.as_ref() } {
            None => 0,
            Some(b) if offset >= b.buf().length() => {
                return Err(format!("set_buffer({index}): offset {offset} at or past the buffer's {}", b.buf().length()))
            }
            Some(b) => b.buf().gpu_address() + offset,
        };
        get(enc)?.write(index, ArgumentType::Buffer, word)
    })
}

/// `setTexture:atIndex:`: the texture's `gpuResourceID`; no texture writes 0.
#[no_mangle]
pub extern "C" fn xm2v_argument_encoder_set_texture(enc: *const XArgumentEncoder, tex: *mut XTexture, index: u32) -> bool {
    guard(false, || {
        let word = unsafe { tex.as_ref() }.map_or(0, |t| t.tex().gpu_resource_id().to_bits());
        get(enc)?.write(index, ArgumentType::Texture, word)
    })
}

/// `setSamplerState:atIndex:`: the sampler state's `gpuResourceID`; none writes 0.
#[no_mangle]
pub extern "C" fn xm2v_argument_encoder_set_sampler(enc: *const XArgumentEncoder, samp: *mut XSampler, index: u32) -> bool {
    guard(false, || {
        let word = unsafe { samp.as_ref() }.map_or(0, |s| s.sampler.gpu_resource_id().to_bits());
        get(enc)?.write(index, ArgumentType::Sampler, word)
    })
}

/// The runtime gives pipeline states no `gpuResourceID` (and refuses a function that reads such a
/// member at its state's making): only nil, 0, can be written.
const NO_PIPELINE_ID: &str = "the runtime gives a pipeline state no gpuResourceID; only nil can be encoded";

#[no_mangle]
pub extern "C" fn xm2v_argument_encoder_set_compute_pipeline(
    enc: *const XArgumentEncoder,
    pso: *mut XComputePipeline,
    index: u32,
) -> bool {
    guard(false, || {
        if !pso.is_null() {
            return Err(format!("set_compute_pipeline({index}): {NO_PIPELINE_ID}"));
        }
        get(enc)?.write(index, ArgumentType::ComputePipelineState, 0)
    })
}

#[no_mangle]
pub extern "C" fn xm2v_argument_encoder_set_render_pipeline(
    enc: *const XArgumentEncoder,
    pso: *mut XRenderPipeline,
    index: u32,
) -> bool {
    guard(false, || {
        if !pso.is_null() {
            return Err(format!("set_render_pipeline({index}): {NO_PIPELINE_ID}"));
        }
        get(enc)?.write(index, ArgumentType::RenderPipelineState, 0)
    })
}

/// `constantDataAtIndex:`: the argument's bytes; at an index no argument has, the arguments' start,
/// as plain Metal answers.
#[no_mangle]
pub extern "C" fn xm2v_argument_encoder_constant_data(enc: *const XArgumentEncoder, index: u32) -> *mut c_void {
    guard(std::ptr::null_mut(), || {
        let enc = get(enc)?;
        let (base, _, _) = enc.mapped()?;
        let offset = place(&enc.layout, index, 0).map_or(0, |p| p.offset);
        if offset > enc.layout.encoded_length {
            return Err(format!("constant {index} at {offset} past the layout's {}", enc.layout.encoded_length));
        }
        Ok(unsafe { base.add(offset as usize) }.cast::<c_void>())
    })
}

/// `newArgumentEncoderForBufferAtIndex:`: the encoder of the argument buffer a pointer member points
/// to; refused for any other member, where Metal answers nil.
#[no_mangle]
pub extern "C" fn xm2v_argument_encoder_new_nested(enc: *const XArgumentEncoder, index: u32) -> *mut XArgumentEncoder {
    guard(std::ptr::null_mut(), || {
        let nested = place(&get(enc)?.layout, index, 0)
            .filter(|p| p.ty == ArgumentType::Buffer)
            .and_then(|p| p.nested)
            .ok_or_else(|| format!("argument {index} points to no argument buffer"))?;
        Ok(boxed(XArgumentEncoder { layout: nested, target: None }))
    })
}
