#!/usr/bin/env python3
"""Stream an encrypted system image (AEA1) out of Apple's IPSW, decrypt it with the key Apple publishes, check every segment.
system.py MEMBER OUT [CLUSTERS]; members: 043-18152-097.dmg.aea (System, 11.7 GB), 043-18205-098.dmg.aea (SystemOS cryptex),
022-19136-098.dmg.aea. The outputs are Apple's: never commit or share them. Needs python3-cryptography and liblzfse1."""
import base64, ctypes, hashlib, hmac, json, struct, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
from cryptography.hazmat.primitives.ciphers.aead import AESGCM
from cryptography.hazmat.primitives.serialization import Encoding, PublicFormat, load_der_private_key, load_pem_private_key
from fetch import curl, directory, rng
def ext(salt, ikm): return hmac.new(salt or bytes(32), ikm, 'sha256').digest()
def exp(prk, info, n):
    o=b''; t=b''; i=1
    while len(o)<n: t=hmac.new(prk,t+info+bytes([i]),'sha256').digest(); o+=t; i+=1
    return o[:n]
def load_any(b):
    if b[:5]==b'-----': return load_pem_private_key(b,None)
    t=b.strip()
    try: t=base64.b64decode(t,validate=True)
    except Exception: t=b
    if len(t)==32: return ec.derive_private_key(int.from_bytes(t,'big'),ec.SECP256R1())
    return load_der_private_key(t,None)
def image(n):
    m,csz,off=directory()[n]
    h=rng(off,off+29); a,b=struct.unpack('<HH',h[26:30]); s=off+30+a+b; hd=rng(s,s+65535)
    assert hd[:4]==b'AEA1' and m==0; prof=hd[4]|hd[5]<<8|hd[6]<<16; al,=struct.unpack('<I',hd[8:12]); ad=hd[12:12+al]; f={}; p=0
    while p<al: l,=struct.unpack('<I',ad[p:p+4]); k,v=ad[p+4:p+l].split(b'\0',1); f[k.decode()]=v; p+=l
    r=json.loads(f['com.apple.wkms.fcs-response']); url=f['com.apple.wkms.fcs-key-url'].decode()
    pem=curl('-L',url); sk=load_any(pem); enc=base64.b64decode(r['enc-request']); ct=base64.b64decode(r['wrapped-key'])
    pkr=sk.public_key().public_bytes(Encoding.X962,PublicFormat.UncompressedPoint)
    dh=sk.exchange(ec.ECDH(),ec.EllipticCurvePublicKey.from_encoded_point(ec.SECP256R1(),enc))
    ks=b'KEM'+struct.pack('>H',16); lx=lambda su,salt,lab,ikm: ext(salt,b'HPKE-v1'+su+lab+ikm); le=lambda su,prk,lab,info,L: exp(prk,struct.pack('>H',L)+b'HPKE-v1'+su+lab+info,L)
    ss=le(ks,lx(ks,b'',b'eae_prk',dh),b'shared_secret',enc+pkr,32); su=b'HPKE'+struct.pack('>HHH',16,1,2)
    ctx=b'\0'+lx(su,b'',b'psk_id_hash',b'')+lx(su,b'',b'info_hash',b''); sec=lx(su,ss,b'secret',b'')
    key=AESGCM(le(su,sec,b'key',ctx,32)).decrypt(le(su,sec,b'base_nonce',ctx,12),ct,b'')
    return s,csz,al,key
base,csz,auth,key=image(sys.argv[1])
def hkdf(ikm,salt,info,n):
    prk=hmac.new(salt or bytes(32),ikm,'sha256').digest(); o=t=b''; i=1
    while len(o)<n: t=hmac.new(prk,t+info+bytes([i]),'sha256').digest(); o+=t; i+=1
    return o[:n]
def ctr(k,d): return Cipher(algorithms.AES(k[32:64]),modes.CTR(k[64:80])).decryptor().update(d)
def get(a,n):
    for t in range(6):
        try:
            d=rng(base+a,base+a+n-1)
            if len(d)==n: return d
        except subprocess.CalledProcessError: pass
        time.sleep(2**t)
    raise SystemExit('download failed')
h=get(0,12+auth+144); q=12+auth; amk=hkdf(key,h[q:q+32],b'AEA_AMK'+h[4:8],32)
size,enc,seg,per,comp,chk=struct.unpack('<QQIIBB',ctr(hkdf(amk,b'',b'AEA_RHEK',80),h[q+64:q+112])[:26])
print('size',size,'encoded',enc,'segment',seg,'per cluster',per,'compression',comp,'checksum',chk,flush=True)
assert enc==csz and 0<seg<1<<26; cl={0:0,1:8,2:32}[chk]; pos=q+144; hl=per*(8+cl)
n=(size+seg*per-1)//(seg*per); lim=int(sys.argv[3]) if len(sys.argv)>3 else n
assert chr(comp) in '-e' or comp==0
L=ctypes.CDLL('liblzfse.so.1'); L.lzfse_decode_buffer.restype=ctypes.c_size_t
def lz(x,n):
    o=ctypes.create_string_buffer(n+1); r=L.lzfse_decode_buffer(o,ctypes.c_size_t(n+1),x,ctypes.c_size_t(len(x)),None); assert r==n,(r,n); return o.raw[:n]
def plan():
    p=pos
    for c in range(lim):
        ck=hkdf(amk,b'',b'AEA_CK'+struct.pack('<I',c),32); hd=ctr(hkdf(ck,b'',b'AEA_CHEK',80),get(p,hl)); body=p+hl+32+32*per
        s=[(struct.unpack('<II',hd[i*(8+cl):i*(8+cl)+8]),hd[i*(8+cl)+8:(i+1)*(8+cl)]) for i in range(per)]; tot=sum(x[0][1] for x in s)
        yield c,ck,s,body,tot; p=body+tot
def work(a):
    c,ck,s,body,tot=a; d=get(body,tot); o=bytearray(); p=0
    for i,((dec,raw),sum_) in enumerate(s):
        if not dec: continue
        x=ctr(hkdf(ck,b'',b'AEA_SK'+struct.pack('<I',i),80),d[p:p+raw]); p+=raw
        if raw!=dec: x=lz(x,dec)
        if chk==2: assert hashlib.sha256(x).digest()==sum_, ('checksum',c,i)
        o+=x
    return c,bytes(o)
t=time.time(); done=0
with open(sys.argv[2],'wb') as f, ThreadPoolExecutor(3) as ex:
    pend=[]
    def flush():
        global done
        c,o=pend.pop(0).result(); f.seek(c*seg*per); f.write(o); done+=len(o); print(c+1,'/',n,'%.0f MB/s'%(done/1e6/(time.time()-t)),flush=True)
    for a in plan():
        pend.append(ex.submit(work,a))
        if len(pend)>=4: flush()
    while pend: flush()
print('complete' if lim==n else 'partial',done,'of',size)
