"""Compile wpa_supplicant 2.11 (WPA2-PSK, wireless extensions only) without make. Needs `pip install ziglang`."""
import subprocess,sys,os,concurrent.futures as cf,re
R,O,OUT=sys.argv[1:4]  # source folder, folder for object files, output file
D='CONFIG_DRIVER_WEXT CONFIG_BACKEND_FILE CONFIG_NO_RANDOM_POOL CONFIG_NO_CONFIG_WRITE CONFIG_CRYPTO_INTERNAL CONFIG_NO_STDOUT_DEBUG_X CONFIG_SHA256 CONFIG_NO_WPA_PASSPHRASE_X CONFIG_NO_CONFIG_BLOBS CONFIG_INTERNAL_AES CONFIG_INTERNAL_SHA1 CONFIG_INTERNAL_SHA256 CONFIG_INTERNAL_MD5'.split()
F='''wpa_supplicant/config.c wpa_supplicant/config_file.c wpa_supplicant/notify.c wpa_supplicant/bss.c wpa_supplicant/eap_register.c wpa_supplicant/op_classes.c wpa_supplicant/rrm.c wpa_supplicant/twt.c wpa_supplicant/robust_av.c wpa_supplicant/wmm_ac.c
wpa_supplicant/main.c wpa_supplicant/wpa_supplicant.c wpa_supplicant/events.c wpa_supplicant/bssid_ignore.c wpa_supplicant/wpas_glue.c wpa_supplicant/scan.c
src/utils/common.c src/utils/wpa_debug.c src/utils/wpabuf.c src/utils/bitfield.c src/utils/ip_addr.c src/utils/crc32.c src/utils/config.c src/utils/os_unix.c src/utils/eloop.c src/utils/uuid.c
src/rsn_supp/wpa.c src/rsn_supp/preauth.c src/rsn_supp/pmksa_cache.c src/rsn_supp/wpa_ie.c src/common/wpa_common.c src/common/ieee802_11_common.c src/common/hw_features_common.c src/common/ctrl_iface_common.c src/common/ptksa_cache.c src/common/dragonfly.c
src/drivers/driver_wext.c src/drivers/driver_common.c src/drivers/drivers.c src/drivers/linux_ioctl.c src/drivers/netlink.c src/drivers/rfkill.c src/l2_packet/l2_packet_linux.c
src/crypto/crypto_internal.c src/crypto/crypto_internal-cipher.c src/crypto/aes-internal.c src/crypto/aes-internal-enc.c src/crypto/aes-internal-dec.c src/crypto/aes-unwrap.c src/crypto/aes-wrap.c src/crypto/aes-omac1.c src/crypto/aes-cbc.c src/crypto/aes-ctr.c src/crypto/aes-encblock.c
src/crypto/sha1.c src/crypto/sha1-internal.c src/crypto/sha1-pbkdf2.c src/crypto/sha1-prf.c src/crypto/sha1-tlsprf.c src/crypto/sha256.c src/crypto/sha256-internal.c src/crypto/sha256-prf.c src/crypto/md5.c src/crypto/md5-internal.c src/crypto/md4-internal.c src/crypto/rc4.c src/crypto/des-internal.c
'''.split()
Z=[sys.executable,'-m','ziglang','cc','-target','arm-linux-musleabi','-mcpu=arm926ej_s','-Os','-w','-fno-sanitize=all','-ffunction-sections','-fdata-sections','-I'+R+'/src','-I'+R+'/src/utils','-I'+R+'/wpa_supplicant']+['-D'+d for d in D]
def c(f):
    o=O+'/'+f.replace('/','_')[:-2]+'.o'
    if os.path.exists(o) and '-f' not in sys.argv: return o,''
    r=subprocess.run(Z+['-c',R+'/'+f,'-o',o],capture_output=True,text=True)
    return o,'' if r.returncode==0 else f+': '+'\n'.join(l for l in r.stderr.splitlines() if 'error' in l)[:600]
open(R+'/wpa_supplicant/.config','a').close()
with cf.ThreadPoolExecutor(8) as p: rs=list(p.map(c,[f for f in F if os.path.exists(R+'/'+f) or print('missing',f)]))
for _,e in rs:
    if e: print(e)
r=subprocess.run(Z+['-static','-s','-Wl,--gc-sections','-o',OUT]+[o for o,e in rs if not e]+[os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),'sync.c')],capture_output=True,text=True)
print('link',r.returncode);print('\n'.join(sorted(set(re.findall(r'undefined symbol: .*',r.stderr)))[:60]) or r.stderr[:1500])
if r.returncode==0: print(os.path.getsize(OUT))
