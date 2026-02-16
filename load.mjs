import fs from 'fs'

const RPC_URL = 'http://127.0.0.1:18081'
const FIRST_BLOCK = 3000000
const LAST_BLOCK  = 3020000

// ~10 GB for full monero blockchain
loadBlockchainData()



async function loadBlockchainData() {
    if (fs.existsSync(`data/tx_pub_keys.bin`)) { fs.rmSync(`data/tx_pub_keys.bin`) }
    if (fs.existsSync(`data/out_keys.bin`)) { fs.rmSync(`data/out_keys.bin`) }
    if (fs.existsSync(`data/vout_counts.bin`)) { fs.rmSync(`data/vout_counts.bin`) }
    if (fs.existsSync(`data/tags.bin`)) { fs.rmSync(`data/tags.bin`) }
    // File streams
    const txPubKeysFile = fs.openSync(`data/tx_pub_keys.bin`, 'a')
    const outKeysFile = fs.openSync(`data/out_keys.bin`, 'a')
    const voutCountFile = fs.openSync(`data/vout_counts.bin`, 'a')
    const tagsFile = fs.openSync(`data/tags.bin`, 'a')

    const BLOCKS_BATCH = 10

    let height = FIRST_BLOCK

    function getNextBlock() {
        if ((height-1) >= LAST_BLOCK) return undefined
        return height++
    }

    async function processBlocks(amount) {
        let pubkeys = [], voutCounts = [], outKeys = [], tags = []
        let blocksFetchTime = 0, txFetchTime = 0, processTime = 0, start = performance.now()

        function process(txs) {
            for (let txData of txs) {
                const txDetailsS = parseMoneroTx(txData.as_hex || txData.pruned_as_hex);
                if (txDetailsS.outputs.length === 0) { continue }
                // console.log(bytesToHex(txDetailsS.extra))
                const txPubKey = extractTxPubKey(txDetailsS.extra)
                if (!txPubKey) { console.log('=== txPubKey is null, skip'); continue }
                pubkeys.push(txPubKey)
                voutCounts.push(txDetailsS.outputs.length)
                for (let i = 0; i < txDetailsS.outputs.length; i++) {
                    const { outKey, viewTag } = txDetailsS.outputs[i]
                    outKeys.push(outKey)
                    tags.push(viewTag === null ? 0 : 1, viewTag || 0)
                }
            }
        }
        for (let i = 0; i < amount; i+=BLOCKS_BATCH) {
            const hashesArr = await Promise.all(Array(BLOCKS_BATCH).fill(0).map(getNextBlock).filter(x => x !== undefined).map(getBlockHashes))
            blocksFetchTime += performance.now() - start; start = performance.now()
            const hashes = [].concat(...hashesArr)
            const txs = await getTxDetails(hashes)
            txFetchTime += performance.now() - start; start = performance.now()
            process(txs)
            processTime += performance.now() - start; start = performance.now()
        }
        return { pubkeys, voutCounts, outKeys, tags, blocksFetchTime, txFetchTime, processTime }
    }

    while (true) {
        const writeBatch = 1000
        let { pubkeys, voutCounts, outKeys, tags, blocksFetchTime, txFetchTime, processTime } = await processBlocks(writeBatch)
        if (pubkeys.length === 0 && voutCounts.length === 0 && outKeys.length === 0) {
            break
        }

        const pubkeysB = Buffer.alloc(pubkeys.length * 64)
        for (let i = 0; i < pubkeys.length; i++) { pubkeysB.set(pubkeys[i], i * 64) }
        console.log(`${height}(-${LAST_BLOCK-height}) block (${pubkeys.length} txs / ${outKeys.length} outputs) | blocks-> ${blocksFetchTime|0} ms | tx-> ${txFetchTime|0} ms | process ${processTime|0} ms`);

        fs.writeSync(txPubKeysFile, pubkeysB);

        const voutB = Buffer.alloc(4 * voutCounts.length)
        for (let i = 0; i < voutCounts.length; i++) { voutB.writeUInt32LE(voutCounts[i], i*4) }
        fs.writeSync(voutCountFile, voutB)
        const outkeysB = Buffer.concat(outKeys)
        fs.writeSync(outKeysFile, outkeysB)
        fs.writeSync(tagsFile, Buffer.from(tags))
    }

    fs.closeSync(txPubKeysFile)
    fs.closeSync(outKeysFile)
    fs.closeSync(voutCountFile)
    fs.closeSync(tagsFile)
    console.log('Finished syncing files.')
}

async function getBlockHashes(height) {
    const response = await fetch(`${RPC_URL}/json_rpc`, {
        method: 'POST',
        body: JSON.stringify({
            jsonrpc: '2.0',
            id: '0',
            method: 'get_block',
            params: { height }
        })
    }).then(r => r.json())
    const result = response.result
    const txHashes = [result.miner_tx_hash, ...(result.tx_hashes || [])]
    return txHashes
}

async function getTxDetails(tx_hashes) {
    const response = await fetch(`${RPC_URL}/get_transactions`, {
        method: 'POST',
        body: JSON.stringify({ txs_hashes: tx_hashes, /* decode_as_json: true */ })
    }).then(r => r.json())
    return response.txs || []
}


function parseMoneroTx(hex) {
  const reader = BufferReader(Buffer.from(hex, 'hex'))
  const version = reader.readVarint()
  const unlockTime = reader.readVarint()
  const vinCount = reader.readVarint()
  for (let i = 0; i < vinCount; i++) {
    const type = reader.readByte()
    if (type === 0xff) { // txin_gen
      reader.readVarint() // height
    } else if (type === 0x02) { // txin_to_key
      reader.readVarint() // amount
      const keyOffsetsCount = reader.readVarint()
      for (let j = 0; j < keyOffsetsCount; j++) {
        reader.readVarint() // key offset
      }
      reader.readBytes(32) // key_image
    }
  }
  const voutCount = reader.readVarint()
  const outputs = []
  for (let i = 0; i < voutCount; i++) {
        const amount = reader.readVarint()
        const type = reader.readByte()
        if (type === 0x02) {
            const outKey = reader.readBytes(32)
            outputs.push({ outKey, viewTag: null })
        } else if (type === 0x03) {
            const outKey = reader.readBytes(32)
            const viewTag = reader.readByte()
            outputs.push({ outKey, viewTag })
        }
  }
  const extraLength = reader.readVarint()
  const extra = reader.readBytes(extraLength)

  return {
    version,
    outputs,
    extra
  }
}


function fromBytes(hex) {
    // Copy array to not mess it up.
    const normed = u8fr(hex, L);
    // adjust first LE byte = last BE byte
    const lastByte = hex[31];
    normed[31] = lastByte & ~0x80;
    const y = bytesToNumLE(normed);
    if (y < 0n || y >= P) { throw new Error('bad number: out of range') }
    const y2 = M(y * y); // y²
    const u = M(y2 - 1n); // u=y²-1
    const v = M(d * y2 + 1n); // v=dy²+1
    let { isValid, value: x } = uvRatio(u, v); // (uv³)(uv⁷)^(p-5)/8; square root
    if (!isValid)
        throw new Error('bad point: y not sqrt'); // not square root: bad point
    const isXOdd = (x & 1n) === 1n; // adjust sign of x coordinate
    const isLastByteOdd = (lastByte & 0x80) !== 0; // x_0, last bit
    if (x === 0n && isLastByteOdd)
        throw new Error('bad point: x==0, isLastByteOdd'); // x=0, x_0=1
    if (isLastByteOdd !== isXOdd)
        x = M(-x);
    return { X: x, Y: y, Z: 1n, T: M(x * y) }; // Z=1, T=xy
}

const u8fr = (buf) => Uint8Array.from(buf);
const M = (a, b = P) => { const r = a % b; return r >= 0n ? r : b + r; };
const P_MASK = (1n << 255n) - 1n;
const ReductionFAST = (num) => {
  // console.assert(num < P*P, 'don\'t user ReductionFAST for numbers > P * P')
  let r = (num >> 255n) * 19n + (num & P_MASK);
  r = (r >> 255n) * 19n + (r & P_MASK);
  return r >= P ? r - P : r;
};
const L = 2n ** 252n + 27742317777372353535851937790883648493n;
const P = 0x7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffedn
const d = 0x52036cee2b6ffe738cc740797779e89800700a4d4141d8ab75eb4dca135978a3n
const pow2 = (x, power) => {
    // pow2(x, 4) == x^(2^4)
    let r = x;
    while (power-- > 0) {
        r = ReductionFAST(r * r);
    }
    return r;
};
const pow_2_252_3 = (x) => {
    const x2 = ReductionFAST(x * x); // x^2,       bits 1
    const b2 = ReductionFAST(x2 * x); // x^3,       bits 11
    const b4 = ReductionFAST(pow2(b2, 2) * b2); // x^(2^4-1), bits 1111
    const b5 = ReductionFAST(pow2(b4, 1) * x); // x^(2^5-1), bits 11111
    const b10 = ReductionFAST(pow2(b5, 5) * b5); // x^(2^10)
    const b20 = ReductionFAST(pow2(b10, 10) * b10); // x^(2^20)
    const b40 = ReductionFAST(pow2(b20, 20) * b20); // x^(2^40)
    const b80 = ReductionFAST(pow2(b40, 40) * b40); // x^(2^80)
    const b160 = ReductionFAST(pow2(b80, 80) * b80); // x^(2^160)
    const b240 = ReductionFAST(pow2(b160, 80) * b80); // x^(2^240)
    const b250 = ReductionFAST(pow2(b240, 10) * b10); // x^(2^250)
    const pow_p_5_8 = ReductionFAST(pow2(b250, 2) * x); // < To pow to (p+3)/8, multiply it by x.
    return pow_p_5_8;
};
const RM1 = 0x2b8324804fc1df0b2b4d00993dfbd7a72f431806ad2fe478c4ee1b274a0ea0b0n; // √-1
const uvRatio = (u, v) => {
    const v3 = M(v * v * v); // v³
    const v7 = M(v3 * v3 * v); // v⁷
    const pow = pow_2_252_3(ReductionFAST(u * v7)); // (uv⁷)^(p-5)/8
    let x = M(u * v3 * pow); // (uv³)(uv⁷)^(p-5)/8
    const vx2 = M(v * x * x); // vx²
    const root1 = x; // First root candidate
    const root2 = M(x * RM1); // Second root candidate; RM1 is √-1
    const useRoot1 = vx2 === u; // If vx² = u (mod p), x is a square root
    const useRoot2 = vx2 === M(-u); // If vx² = -u, set x <-- x * 2^((p-1)/4)
    const noRoot = vx2 === M(-u * RM1); // There is no valid root, vx² = -u√-1
    if (useRoot1)
        x = root1;
    if (useRoot2 || noRoot)
        x = root2; // We return root2 anyway, for const-time
    if ((M(x) & 1n) === 1n)
        x = M(-x); // edIsNegative
    return { isValid: useRoot1 || useRoot2, value: x };
};

function extractTxPubKey(extra) {
    let reader = BufferReader(extra), tag = 0
    while (tag = reader.readByte()) {
        switch (tag) {
            case 0x01: { // TX public key
                const bytes = new Uint8Array(reader.readBytes(32))
                try {
                    const { Y, X, } = fromBytes(bytes)
                    return numTo32bLE(Y).concat(numTo32bLE(X))
                } catch(e) {
                    console.log('invalid point:', bytesToHex(bytes))
                    break
                }
            }
            case 0x02: { reader.readVarint(); break }
            case 0x03: { reader.readVarint(); break }
            case 0x04: {
                const count = reader.readVarint()
                reader.readBytes(count * 32)
                break
            }
            default: return null
        }
    }
    return null;
}

function BufferReader(buffer) {
    let offset = 0
    return {
        readVarint() {
            let result = 0
            let shift = 0
            while (true) {
                const byte = buffer[offset++]
                result += (byte & 0x7f) << shift
                if (!(byte & 0x80)) break
                shift += 7
            }
            return result
        },
        readByte() { return buffer[offset++] },
        readBytes(n) {
            const bytes = buffer.subarray(offset, offset + n)
            offset += n
            return bytes
        }
    }
}

function reverseHex(hex) {
    if (hex.length % 2 !== 0) throw new Error("Invalid hex length");
    return Buffer.from(hex, 'hex').reverse().toString('hex');
}
const bytesToHex = (b) => Array.from(b).map((e) => e.toString(16).padStart(2, '0')).join('');
const bytesToNumLE = (b) => BigInt('0x' + reverseHex(bytesToHex(b)));
function hexToBytes(s) { const b = new Array(s.length / 2); for (let i = 0; i < b.length; i++) { b[i] = parseInt(s.substr(i*2, 2), 16) } return b }
const numTo32bLE = (num) => hexToBytes(num.toString(16).padStart(64, '0')).reverse();
