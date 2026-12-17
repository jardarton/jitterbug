// Multiplication by the FNV-1a prime (2^40 + 435) in two unsigned halves.
function hash(bytes) {
    let hi = 0xcbf29ce4, lo = 0x84222325;
    for (let i = 0; i < bytes.length; i++) {
        lo = (lo ^ bytes[i]) >>> 0;
        const product = lo * 435;
        hi = (hi * 435 + lo * 256 + Math.floor(product / 4294967296)) >>> 0;
        lo = product >>> 0;
    }
    return [hi, lo].map(n => n.toString(16).padStart(8, '0')).join('');
}

if (typeof module !== 'undefined') module.exports = hash;
