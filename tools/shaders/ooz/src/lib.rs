/// Decode one independent Oodle stream, returning zero on failure.
///
/// # Safety
/// The caller supplies disjoint buffers valid for n readable and size
/// writable bytes respectively, for the duration of this call.
#[no_mangle]
pub unsafe extern "C" fn o2n_ooz(src: *const u8, n: usize, dst: *mut u8, size: usize) -> usize {
    std::panic::catch_unwind(|| {
        let input = std::slice::from_raw_parts(src, n);
        let output = std::slice::from_raw_parts_mut(dst, size);
        oozextract::Extractor::new()
            .read_from_slice(input, output)
            .unwrap_or(0)
    })
    .unwrap_or(0)
}
