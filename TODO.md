# OpenZL JNI Feature Checklist

## Core compression workflow
- [x] Byte-array compression/decompression via `OpenZLCompressor`
- [x] Direct `ByteBuffer` compression/decompression with `OpenZLBufferManager`
- [x] Compression bound helper `OpenZLCompressor.maxCompressedSize`
- [ ] Incremental streaming within one frame, waiting for upstream [#1073](https://github.com/meta/openzl/issues/1073)

## Configuration & introspection
- [x] Graph selection through `OpenZLGraph`
- [x] Configuration serialization (`serialize`, `serializeToJson`)
- [x] Frame metadata inspection via `OpenZLCompressionInfo`
- [x] Compression-level get/set with `OpenZLCompressionLevel`
- [x] Frame format version get/set, including format 24 for OpenZL 0.2.0 readers
- [x] Typed options for global compression and decompression parameters
- [ ] Expose graph-local and codec-local parameters when registering graphs and nodes

## Profiles & higher-level graphs
- [x] Pre-built profiles exposed through `OpenZLProfile`
- [x] One upstream profile argument via `configureProfile` and the training overloads
- [x] Compression-level persistence across resets/profile switches
- [x] CLI profile discovery and training from sample arrays or directories
- [x] OpenZL 0.3.0 LZ, big-endian numeric and SDDL2 profiles
- [x] Dictionary bundle training and loading for compression/decompression
- [x] Expose the upstream training candidate limit and target format
- [x] Standalone numeric Transformer and serializable brute-force graph configuration
- [x] Dictionary bundle support in the Protobuf-specific conversion/training API
- [x] Optional codec output cache control
- [x] Lazy Java dictionary-bundle provider with frame bundle-ID lookup
- [x] Codec fusion control
- [x] Advanced LZ parameters and strategy selection
- [x] Native error codes/context and warning snapshots for typed operations

## SDDL and structured data
- [x] SDDL compilation (`OpenZLSddl.compile`)
- [x] Configuring compiled SDDL programs (`configureSddl`)
- [x] Compression-level interplay with SDDL (tested)
- [x] Structured Protobuf compression and decoding using registered descriptors
- [x] SDDL compiler diagnostics with source names, ranges and excerpts

## Typed/numeric helpers
- [x] Mixed typed multi-input frames and typed outputs (snapshot arrays/buffers)
- [x] Numeric array helpers (`compressInts`, `compressLongs`, `compressFloats`, `compressDoubles`)

## Buffering & memory management
- [x] Off-heap buffer pooling (`OpenZLBufferManager`)
- [x] Direct-buffer compressor convenience (`compress(src, buffers)` variants)
- [x] Data arena support (wrapping `ZL_CCtx_setDataArena` etc.)
- [x] Borrow direct input buffers for synchronous typed multi-input compression

## Build & packaging
- [x] Cross-platform native classifiers via CI
- [x] JNI packaging with classifier jars
- [x] Manually dispatched CI pipeline for signing and staging Maven Central packages for approval
