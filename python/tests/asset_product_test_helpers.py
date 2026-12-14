"""Encode and check the flat SPRD v2 asset envelope and SPDI v1 binary product index."""

import struct
import uuid


PRODUCT_MAGIC = 0x44525053
PRODUCT_VERSION = 2
PRODUCT_HEADER = struct.Struct('<IIII16sQQQQ')

PRODUCT_INDEX_MAGIC = 0x49445053
PRODUCT_INDEX_VERSION = 1
PRODUCT_INDEX_HEADER = struct.Struct('<IIIIQQ')
PRODUCT_INDEX_ENTRY = struct.Struct('<QII16s')


def checksum(body):
    value = 14695981039346656037
    for byte in body:
        value = ((value ^ byte) * 1099511628211) & ((1 << 64) - 1)
    return value


def product_bytes(identity, header_body, bulk=b''):
    bulk_sum = checksum(bulk) if bulk else 0
    return (PRODUCT_HEADER.pack(PRODUCT_MAGIC, PRODUCT_VERSION, 0, 0, uuid.UUID(identity).bytes,
                                len(header_body), checksum(header_body), len(bulk), bulk_sum)
            + header_body + bulk)


def product_body(data, expected_identity):
    if len(data) < PRODUCT_HEADER.size:
        raise ValueError('Truncated product envelope')
    magic, version, flags, codec_id, identity, hdr_len, hdr_sum, bulk_len, bulk_sum = PRODUCT_HEADER.unpack_from(data)
    if magic != PRODUCT_MAGIC or version != PRODUCT_VERSION or flags != 0 or codec_id != 0:
        raise ValueError('Unsupported product envelope')
    if identity != uuid.UUID(expected_identity).bytes:
        raise ValueError('Product identity mismatch')
    if PRODUCT_HEADER.size + hdr_len + bulk_len != len(data):
        raise ValueError('Product length mismatch')
    header_body = data[PRODUCT_HEADER.size:PRODUCT_HEADER.size + hdr_len]
    bulk = data[PRODUCT_HEADER.size + hdr_len:]
    if hdr_sum != checksum(header_body):
        raise ValueError('Product header checksum mismatch')
    expected_bulk_sum = checksum(bulk) if bulk else 0
    if bulk_sum != expected_bulk_sum:
        raise ValueError('Product bulk checksum mismatch')
    return header_body


def product_index_bytes(entries):
    items = []
    for path, identity in entries:
        encoded_path = path.encode('utf-8')
        items.append((checksum(encoded_path), encoded_path, uuid.UUID(identity).bytes))
    items.sort(key=lambda item: (item[0], item[1]))
    string_table = bytearray()
    entry_table = bytearray()
    for path_hash, encoded_path, id_bytes in items:
        offset = len(string_table)
        string_table.extend(encoded_path)
        entry_table.extend(PRODUCT_INDEX_ENTRY.pack(path_hash, offset, len(encoded_path), id_bytes))
    body = bytes(entry_table) + bytes(string_table)
    body_sum = checksum(body) if body else 0
    header = PRODUCT_INDEX_HEADER.pack(PRODUCT_INDEX_MAGIC, PRODUCT_INDEX_VERSION, 0,
                                       len(items), len(string_table), body_sum)
    return header + body


def parse_product_index(data):
    if len(data) < PRODUCT_INDEX_HEADER.size:
        raise ValueError('Truncated product index')
    magic, version, flags, count, str_size, body_sum = PRODUCT_INDEX_HEADER.unpack_from(data)
    if magic != PRODUCT_INDEX_MAGIC or version != PRODUCT_INDEX_VERSION or flags != 0:
        raise ValueError('Unsupported product index')
    entries_size = count * PRODUCT_INDEX_ENTRY.size
    if PRODUCT_INDEX_HEADER.size + entries_size + str_size != len(data):
        raise ValueError('Product index size mismatch')
    body = data[PRODUCT_INDEX_HEADER.size:]
    expected_sum = checksum(body) if body else 0
    if body_sum != expected_sum:
        raise ValueError('Product index checksum mismatch')
    str_base = PRODUCT_INDEX_HEADER.size + entries_size
    result = []
    for i in range(count):
        _, offset, length, id_bytes = PRODUCT_INDEX_ENTRY.unpack_from(data, PRODUCT_INDEX_HEADER.size + i * PRODUCT_INDEX_ENTRY.size)
        path = data[str_base + offset:str_base + offset + length].decode('utf-8')
        result.append({'path': path, 'id': str(uuid.UUID(bytes=id_bytes)).upper()})
    return result
