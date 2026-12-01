## Context

The user approved adding v5 after reviewing v4 versus v5 identity ownership. This is an additive Core API change, independent of the proposed City targets. `Uuid::data` is already stored in canonical textual octet order; its native `word/u32` views must not be hashed for v5.

## Goals / Non-Goals

**Goals:** portable deterministic UUID v5, exact name-byte semantics, Python City compatibility and unchanged existing UUID behavior.

**Non-Goals:** SHA-256 extraction, Network changes, a public general SHA-1 API, namespace registry, Unicode/path normalization, project ID migration or a new target/module.

## Decisions

- Add `static Uuid CreateNameV5(const Uuid &nameSpace, std::string_view name)` to `core/util/Uuid.h`. Names are bytes; text callers provide UTF-8/canonicalization. Empty names, embedded zero bytes and nil namespaces are valid. Inputs whose namespace+name bit length exceeds SHA-1's 64-bit length field return nil, following Uuid's existing explicit empty-result convention.
- Implement only the required SHA-1 stream in an unnamed namespace in existing `Uuid.cpp`, with fixed-size state/block/schedule storage. Hash the 16 namespace octets followed by the entire name, truncate the digest to 128 bits and set version 5 / RFC variant bits. No allocation, mutable global state or third-party runtime dependency is needed.
- Use fixed-width unsigned arithmetic, explicit big-endian SHA words/length/output and byte conversion independent of plain-char signedness. Existing v4, seeded API, parser, formatting and 16-byte layout remain unchanged.
- Validate against RFC 9562 Appendix A.4 and independently generated Python/hashlib vectors covering padding boundaries, long messages, binary/UTF-8 input and the current City project namespace. Keep test vectors in CoreTest so Core does not depend on project files.

## Risks / Trade-offs

- [Incorrect namespace byte order, padding or version/variant masking] -> standard and non-symmetric namespace vectors, all padding transition sizes and binary names.
- [Accidental normalization/truncation] -> embedded NUL, non-ASCII bytes, case/path-sensitive and sliced string_view tests.
- [Project-specific logic leaks into Core] -> generic API/implementation only; City vectors are test inputs, and all current project IDs remain unchanged.
- [Name length overflow] -> validate length before addition/multiplication or reading bytes; nil is the documented unsupported-length result.

## References

- [RFC 9562 section 5.5 and Appendix A.4](https://www.rfc-editor.org/rfc/rfc9562.html#section-5.5): UUID-v5 format and reference value.
- [RFC 3174 sections 4-6](https://www.rfc-editor.org/rfc/rfc3174.html#section-4): SHA-1 padding and compression specification. The implementation is written for this small internal use, not copied from the RFC's sample C code.
