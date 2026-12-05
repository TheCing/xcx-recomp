#include "coop_native_net.h"
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>

/* Datagram layouts. Every datagram starts with 'X','O', version 1, type.

   CALL    (guest to host, 100 bytes)  guest nonce 16, guest ECDH public key 64, zero 16
   ANSWER  (host to guest, 100 bytes)  guest nonce 16, host nonce 16, host ECDH public key 64
   PROOF   (guest to host, 116 bytes)  guest nonce 16, host nonce 16, guest public key 64, tag 16
   WELCOME (host to guest, 52 bytes)   guest nonce 16, host nonce 16, tag 16
   REFUSAL (host to guest, 20 bytes)   guest nonce 16
   DATA    (16-byte header)            part (index<<4 | count), zero 3, counter 8; ciphertext; tag 16
   OPEN    (4 bytes)                   carries nothing; opens the sender's NAT, ignored on receipt

   The answer is never larger than the call, so the host cannot be used to
   amplify traffic toward a forged address. The host keeps nothing for a
   call; it does the one expensive step (ECDH) only for a proof, and waits
   longer after every proof that fails.

   Keys. Z = ECDH(guest ephemeral, host ephemeral). master = HMAC-SHA256(key
   from the password, "XCXO1" || Z || guest nonce || host nonce || guest
   public || host public), computed by CNG's BCRYPT_KDF_HMAC. Each direction's
   AES-256-GCM key is HMAC-SHA256(master, "g2h" or "h2g"). The proof and the
   welcome are GCM tags over their own bytes with counter 0; data counters
   start at 1 and never repeat under a key. The guest proves first: someone
   who only knows the host's address gets nothing from it that depends on the
   password.

   A data message is 16 bytes (messaging acknowledgement 4, messaging
   sequence 4, sender's clock 4, echo of the receiver's clock 4) followed by
   the transport's paired envelope. A message over PART bytes travels as two
   datagrams with consecutive counters. */
enum { T_CALL=1, T_ANSWER=2, T_PROOF=3, T_WELCOME=4, T_REFUSAL=5, T_DATA=6, T_OPEN=7,
       NONCE=16, PUBLIC=64, TAG=16, HEAD=16, PREFIX=16,
       PART=XCX_NATIVE_NET_DATAGRAM-HEAD-TAG, MESSAGE=PREFIX+XCX_NATIVE_NET_INNER,
       HALVES=4,          /* first or second halves waiting for the other */
       SERVICE_QUEUE=16 };/* unacknowledged messaging datagrams (the messaging layer has one outstanding at a time) */
typedef struct Half { uint64_t base,at; unsigned have; size_t size[2]; unsigned char bytes[2][PART]; } Half;
typedef struct Service { uint32_t sequence; uint64_t sent_ms; size_t size; unsigned char bytes[XCX_NATIVE_NET_INNER]; } Service;
struct XcxNativeNet {
    unsigned role,state,have_key;
    XcxNativeNetSend send; void *context;
    BCRYPT_ALG_HANDLE ecdh,aes,hmac;
    BCRYPT_KEY_HANDLE pair,tx,rx;
    unsigned char key[XCX_NATIVE_NET_KEY_BYTES];
    unsigned char public[PUBLIC],nonce[NONCE];          /* this side's current ephemeral */
    unsigned char guest_nonce[NONCE],host_nonce[NONCE];  /* of the connection being proved or established */
    unsigned char proof[116];                            /* guest: kept to repeat */
    uint32_t address; uint16_t port;                     /* where to send; network byte order */
    uint64_t tx_counter,rx_top,rx_seen,rx_unique;
    uint64_t call_ms,proof_ms,open_ms,answer_window_ms,refuse_until_ms;
    unsigned answers_in_window,refusals;
    uint32_t service_tx,service_rx,service_acknowledged;
    Service service[SERVICE_QUEUE]; unsigned service_count;
    Half halves[HALVES];
    uint32_t peer_clock; uint64_t peer_clock_at; int peer_clock_set;
    XcxNativeNetStats stats;
    struct Dtls *dtls;   /* XCX_NATIVE_NET_LINK_DTLS: Mbed TLS carries the handshake and the records */
};
static void begin_connection(XcxNativeNet *n);
static int out(XcxNativeNet *n,const unsigned char *bytes,size_t size,uint32_t address,uint16_t port);
static void count(uint64_t *p);
static void put64(unsigned char *p,uint64_t v);
static uint64_t get64(const unsigned char *p);
static int part(XcxNativeNet *n,uint64_t now,uint32_t address,uint16_t port,unsigned parts,unsigned index,uint64_t counter,
                const unsigned char *plain,size_t piece,unsigned char *result,size_t *result_size,uint32_t *service_sequence);
static int fresh(const XcxNativeNet *n,uint64_t counter);

#ifdef XCX_HAVE_MBEDTLS
/* The DTLS link. Mbed TLS (deps/mbedtls, Apache-2.0) does everything cryptographic: DTLS 1.2 with the one cipher
   suite TLS-ECJPAKE-WITH-AES-128-CCM-8. EC J-PAKE is a password-authenticated key exchange: neither a recorded
   handshake nor one answered by an impostor gives a way to test guesses of the password afterwards; every guess
   costs one handshake with the real host, which the host slows down (refuse_until_ms). The password is the 32-byte
   key the launcher derives. The guest is the DTLS client. The host answers a first hello only with a stateless
   cookie (RFC 6347 HelloVerifyRequest), so a forged source address gets one small datagram and no state.
   This file adds, inside the records: 1 byte (part index << 4 | parts), the 8-byte message counter, then the same
   data message as the other link. DTLS has its own replay window; the counter serves reassembly and the figures. */
#include "mbedtls/ssl.h"
#include "mbedtls/ssl_cookie.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ctr_drbg.h"
enum { D_HEAD=9, D_PART=1162,       /* 1200-byte datagram: 13 record header, 8 nonce, 8 tag, 9 ours */
       D_CANDIDATE_MS=10000 };      /* host: how long one address may hold the handshake */
typedef struct Dtls {
    mbedtls_ssl_context ssl; mbedtls_ssl_config conf; mbedtls_ssl_cookie_ctx cookie;
    mbedtls_entropy_context entropy; mbedtls_ctr_drbg_context drbg;
    int configured;
    uint64_t now,intermediate,final; int timer;
    const unsigned char *in; size_t in_size;
    uint32_t to_address; uint16_t to_port;                 /* where handshake datagrams go */
    uint32_t candidate_address; uint16_t candidate_port; uint64_t candidate_until;
    int suites[2];
} Dtls;
static int dtls_bio_send(void *context,const unsigned char *bytes,size_t size){
    XcxNativeNet *n=context;Dtls *d=n->dtls;
    int established=n->state==XCX_NATIVE_NET_ESTABLISHED;
    (void)out(n,bytes,size,established?n->address:d->to_address,established?n->port:d->to_port);
    return (int)size;
}
static int dtls_bio_recv(void *context,unsigned char *bytes,size_t size){
    Dtls *d=((XcxNativeNet *)context)->dtls;
    if(!d->in)return MBEDTLS_ERR_SSL_WANT_READ;
    size_t n=d->in_size<size?d->in_size:size;memcpy(bytes,d->in,n);d->in=NULL;return (int)n;
}
static void dtls_timer_set(void *context,uint32_t intermediate,uint32_t final){
    Dtls *d=((XcxNativeNet *)context)->dtls;
    d->timer=final!=0;d->intermediate=d->now+intermediate;d->final=d->now+final;
}
static int dtls_timer_get(void *context){
    Dtls *d=((XcxNativeNet *)context)->dtls;
    return !d->timer?-1:d->now>=d->final?2:d->now>=d->intermediate?1:0;
}
static void dtls_free(XcxNativeNet *n){
    Dtls *d=n->dtls;if(!d)return;
    mbedtls_ssl_free(&d->ssl);mbedtls_ssl_config_free(&d->conf);mbedtls_ssl_cookie_free(&d->cookie);
    mbedtls_ctr_drbg_free(&d->drbg);mbedtls_entropy_free(&d->entropy);
    SecureZeroMemory(d,sizeof *d);free(d);n->dtls=NULL;
}
static int dtls_create(XcxNativeNet *n){
    Dtls *d=calloc(1,sizeof *d);if(!d)return 0;
    n->dtls=d;
    mbedtls_ssl_init(&d->ssl);mbedtls_ssl_config_init(&d->conf);mbedtls_ssl_cookie_init(&d->cookie);
    mbedtls_entropy_init(&d->entropy);mbedtls_ctr_drbg_init(&d->drbg);
    d->suites[0]=MBEDTLS_TLS_ECJPAKE_WITH_AES_128_CCM_8;d->suites[1]=0;
    if(mbedtls_ctr_drbg_seed(&d->drbg,mbedtls_entropy_func,&d->entropy,(const unsigned char *)"xcx-online",10) ||
       mbedtls_ssl_config_defaults(&d->conf,n->role==1?MBEDTLS_SSL_IS_SERVER:MBEDTLS_SSL_IS_CLIENT,
                                   MBEDTLS_SSL_TRANSPORT_DATAGRAM,MBEDTLS_SSL_PRESET_DEFAULT))return 0;
    mbedtls_ssl_conf_rng(&d->conf,mbedtls_ctr_drbg_random,&d->drbg);
    mbedtls_ssl_conf_ciphersuites(&d->conf,d->suites);
    mbedtls_ssl_conf_min_tls_version(&d->conf,MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_max_tls_version(&d->conf,MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_handshake_timeout(&d->conf,500,4000);
    if(n->role==1){
        if(mbedtls_ssl_cookie_setup(&d->cookie,mbedtls_ctr_drbg_random,&d->drbg))return 0;
        mbedtls_ssl_conf_dtls_cookies(&d->conf,mbedtls_ssl_cookie_write,mbedtls_ssl_cookie_check,&d->cookie);
    }
    if(mbedtls_ssl_setup(&d->ssl,&d->conf))return 0;
    mbedtls_ssl_set_mtu(&d->ssl,XCX_NATIVE_NET_DATAGRAM);
    mbedtls_ssl_set_bio(&d->ssl,n,dtls_bio_send,dtls_bio_recv,NULL);
    mbedtls_ssl_set_timer_cb(&d->ssl,n,dtls_timer_set,dtls_timer_get);
    return 1;
}
/* Back to the start of a handshake, with the current key. */
static int dtls_reset(XcxNativeNet *n){
    Dtls *d=n->dtls;
    d->in=NULL;d->timer=0;d->candidate_address=0;d->candidate_port=0;d->configured=0;
    if(mbedtls_ssl_session_reset(&d->ssl))return 0;
    if(!n->have_key)return 1;
    if(mbedtls_ssl_set_hs_ecjpake_password(&d->ssl,n->key,sizeof n->key))return 0;
    d->configured=1;return 1;
}
static void dtls_guest_step(XcxNativeNet *n){
    Dtls *d=n->dtls;
    if(!d->configured)return;
    d->to_address=n->address;d->to_port=n->port;
    int r=mbedtls_ssl_handshake(&d->ssl);
    if(r==MBEDTLS_ERR_SSL_WANT_READ || r==MBEDTLS_ERR_SSL_WANT_WRITE)return;
    if(!r){
        if(mbedtls_ssl_get_max_out_record_payload(&d->ssl)<D_HEAD+D_PART){(void)dtls_reset(n);n->state=XCX_NATIVE_NET_CALLING;return;}
        begin_connection(n);return;
    }
    /* The host answers a key that does not match with a fatal alert. Anything else (no answer in time, a host
       that was restarted) starts the call again. */
    int refused=r==MBEDTLS_ERR_SSL_FATAL_ALERT_MESSAGE || r==MBEDTLS_ERR_SSL_INVALID_MAC;
    (void)dtls_reset(n);
    n->state=refused?XCX_NATIVE_NET_REFUSED:XCX_NATIVE_NET_CALLING;
}
static void dtls_host_step(XcxNativeNet *n,uint64_t now){
    Dtls *d=n->dtls;
    int r=mbedtls_ssl_handshake(&d->ssl);
    if(r==MBEDTLS_ERR_SSL_HELLO_VERIFY_REQUIRED){(void)dtls_reset(n);return;}   /* the cookie went out; no state is kept */
    if(r==MBEDTLS_ERR_SSL_WANT_READ || r==MBEDTLS_ERR_SSL_WANT_WRITE){
        /* A hello with a valid cookie was answered: this address holds the handshake for a while. */
        if(!d->candidate_address && d->ssl.MBEDTLS_PRIVATE(state)!=MBEDTLS_SSL_CLIENT_HELLO){
            d->candidate_address=d->to_address;d->candidate_port=d->to_port;d->candidate_until=now+D_CANDIDATE_MS;
        }
        return;
    }
    if(!r && mbedtls_ssl_get_max_out_record_payload(&d->ssl)>=D_HEAD+D_PART){
        n->address=d->to_address;n->port=d->to_port;n->refusals=0;begin_connection(n);return;
    }
    if(r==MBEDTLS_ERR_SSL_INVALID_MAC || r==MBEDTLS_ERR_SSL_FATAL_ALERT_MESSAGE || r==MBEDTLS_ERR_SSL_BAD_INPUT_DATA ||
       r==MBEDTLS_ERR_ECP_VERIFY_FAILED){
        /* The key did not match. Each failure doubles the wait before the next handshake is looked at
           (250 ms up to 32 s), so a password cannot be guessed quickly. */
        count(&n->stats.refused_joins);
        n->refuse_until_ms=now+(UINT64_C(250)<<(n->refusals<7?n->refusals:7));if(n->refusals<7)n->refusals++;
        (void)mbedtls_ssl_send_alert_message(&d->ssl,MBEDTLS_SSL_ALERT_LEVEL_FATAL,MBEDTLS_SSL_ALERT_MSG_BAD_RECORD_MAC);
    }
    (void)dtls_reset(n);
}
static void dtls_tick(XcxNativeNet *n,uint64_t now){
    Dtls *d=n->dtls;d->now=now;d->in=NULL;
    if(n->role==2 && (n->state==XCX_NATIVE_NET_CALLING || n->state==XCX_NATIVE_NET_PROVING))dtls_guest_step(n);
    else if(n->role==1 && n->state==XCX_NATIVE_NET_LISTENING && d->candidate_address){
        if(now>=d->candidate_until)(void)dtls_reset(n);
        else {d->to_address=d->candidate_address;d->to_port=d->candidate_port;dtls_host_step(n,now);}
    }
}
static int dtls_transmit(XcxNativeNet *n,const unsigned char *message,size_t size){
    Dtls *d=n->dtls;unsigned char record[D_HEAD+D_PART];
    unsigned parts=size>D_PART?2:1;size_t offset=0;
    for(unsigned i=0;i<parts;i++){
        size_t piece=parts==1?size:i?size-D_PART:D_PART;
        if(n->tx_counter==UINT64_MAX)return 0;
        record[0]=(unsigned char)(i<<4|parts);put64(record+1,++n->tx_counter);memcpy(record+D_HEAD,message+offset,piece);
        if(mbedtls_ssl_write(&d->ssl,record,D_HEAD+piece)!=(int)(D_HEAD+piece))return 0;
        offset+=piece;
    }
    return 1;
}
static int dtls_receive(XcxNativeNet *n,uint64_t now,uint32_t address,uint16_t port,const unsigned char *b,size_t size,
                        unsigned char *result,size_t *result_size,uint32_t *service_sequence){
    Dtls *d=n->dtls;d->now=now;
    if(size>XCX_NATIVE_NET_DATAGRAM || !d->configured){count(&n->stats.foreign);return 0;}
    if(n->state==XCX_NATIVE_NET_ESTABLISHED){
        unsigned char record[D_HEAD+D_PART+64];
        d->in=b;d->in_size=size;
        int r=mbedtls_ssl_read(&d->ssl,record,sizeof record);
        /* Whatever else the datagram held is dropped: a data datagram of ours is one record. */
        for(unsigned i=0;i<4 && !d->in;i++){unsigned char extra[D_HEAD+D_PART+64];if(mbedtls_ssl_read(&d->ssl,extra,sizeof extra)<=0)break;}
        d->in=NULL;
        if(r<=D_HEAD){count(&n->stats.unauthentic);return 0;}   /* not ours, altered, or seen before: DTLS dropped it */
        unsigned parts=record[0]&15,index=record[0]>>4;uint64_t counter=get64(record+1);size_t piece=(size_t)r-D_HEAD;
        if(!parts || parts>2 || index>=parts || counter<=index || piece>D_PART || (parts==2 && index==0 && piece!=D_PART)){count(&n->stats.foreign);return 0;}
        if(!fresh(n,counter)){count(&n->stats.replayed);return 0;}
        return part(n,now,address,port,parts,index,counter,record+D_HEAD,piece,result,result_size,service_sequence);
    }
    if(n->role==2){
        if((n->state!=XCX_NATIVE_NET_CALLING && n->state!=XCX_NATIVE_NET_PROVING) || address!=n->address || port!=n->port){count(&n->stats.foreign);return 0;}
        count(&n->stats.answers);n->state=XCX_NATIVE_NET_PROVING;
        d->in=b;d->in_size=size;dtls_guest_step(n);d->in=NULL;return 0;
    }
    if(n->state!=XCX_NATIVE_NET_LISTENING || now<n->refuse_until_ms)return 0;
    if(d->candidate_address && now>=d->candidate_until)(void)dtls_reset(n);
    if(d->candidate_address){
        if(address!=d->candidate_address || port!=d->candidate_port){count(&n->stats.foreign);return 0;}
    } else {
        /* At most 20 first answers a second, whoever asks. */
        if(now-n->answer_window_ms>=1000){n->answer_window_ms=now;n->answers_in_window=0;}
        if(n->answers_in_window>=20)return 0;
        n->answers_in_window++;
        unsigned char id[6];memcpy(id,&address,4);memcpy(id+4,&port,2);
        if(mbedtls_ssl_set_client_transport_id(&d->ssl,id,sizeof id))return 0;
    }
    d->to_address=address;d->to_port=port;
    d->in=b;d->in_size=size;dtls_host_step(n,now);if(n->dtls)n->dtls->in=NULL;
    return 0;
}
#endif

static void put32(unsigned char *p,uint32_t v){for(unsigned i=0;i<4;i++)p[i]=(unsigned char)(v>>(8*i));}
static uint32_t get32(const unsigned char *p){uint32_t v=0;for(unsigned i=0;i<4;i++)v|=(uint32_t)p[i]<<(8*i);return v;}
static void put64(unsigned char *p,uint64_t v){for(unsigned i=0;i<8;i++)p[i]=(unsigned char)(v>>(8*i));}
static uint64_t get64(const unsigned char *p){uint64_t v=0;for(unsigned i=0;i<8;i++)v|=(uint64_t)p[i]<<(8*i);return v;}
static void count(uint64_t *p){if(*p!=UINT64_MAX)++*p;}
static int random_bytes(unsigned char *p,ULONG n){return BCRYPT_SUCCESS(BCryptGenRandom(NULL,p,n,BCRYPT_USE_SYSTEM_PREFERRED_RNG));}
static void head(unsigned char *p,unsigned type){p[0]='X';p[1]='O';p[2]=1;p[3]=(unsigned char)type;}
static int out(XcxNativeNet *n,const unsigned char *bytes,size_t size,uint32_t address,uint16_t port){
    if(!address || !port)return 1;
    count(&n->stats.datagrams_sent);return n->send(n->context,bytes,size,address,port);
}

/* A fresh ECDH P-256 key pair and nonce for this side. */
static int ephemeral(XcxNativeNet *n){
    if(n->pair){BCryptDestroyKey(n->pair);n->pair=NULL;}
    unsigned char blob[sizeof(BCRYPT_ECCKEY_BLOB)+PUBLIC];ULONG size=0;
    if(!BCRYPT_SUCCESS(BCryptGenerateKeyPair(n->ecdh,&n->pair,256,0)) ||
       !BCRYPT_SUCCESS(BCryptFinalizeKeyPair(n->pair,0)) ||
       !BCRYPT_SUCCESS(BCryptExportKey(n->pair,NULL,BCRYPT_ECCPUBLIC_BLOB,blob,sizeof blob,&size,0)) ||
       size!=sizeof blob || !random_bytes(n->nonce,NONCE))return 0;
    memcpy(n->public,blob+sizeof(BCRYPT_ECCKEY_BLOB),PUBLIC);return 1;
}
static int hmac(XcxNativeNet *n,const unsigned char *key,const char *label,unsigned char *result){
    BCRYPT_HASH_HANDLE h=NULL;
    int ok=BCRYPT_SUCCESS(BCryptCreateHash(n->hmac,&h,NULL,0,(PUCHAR)key,32,0)) &&
        BCRYPT_SUCCESS(BCryptHashData(h,(PUCHAR)label,(ULONG)strlen(label),0)) &&
        BCRYPT_SUCCESS(BCryptFinishHash(h,result,32,0));
    if(h)BCryptDestroyHash(h);
    return ok;
}
/* Both directions' keys from the other side's public key and both nonces. */
static int derive(XcxNativeNet *n,const unsigned char *their_public,const unsigned char *guest_nonce,
                  const unsigned char *host_nonce,const unsigned char *guest_public,
                  const unsigned char *host_public,BCRYPT_KEY_HANDLE *tx,BCRYPT_KEY_HANDLE *rx){
    unsigned char blob[sizeof(BCRYPT_ECCKEY_BLOB)+PUBLIC];
    BCRYPT_ECCKEY_BLOB header={BCRYPT_ECDH_PUBLIC_P256_MAGIC,32};
    memcpy(blob,&header,sizeof header);memcpy(blob+sizeof header,their_public,PUBLIC);
    BCRYPT_KEY_HANDLE theirs=NULL;BCRYPT_SECRET_HANDLE secret=NULL;
    unsigned char transcript[2*NONCE+2*PUBLIC],master[32],g2h[32],h2g[32];ULONG size=0;int ok=0;
    memcpy(transcript,guest_nonce,NONCE);memcpy(transcript+NONCE,host_nonce,NONCE);
    memcpy(transcript+2*NONCE,guest_public,PUBLIC);memcpy(transcript+2*NONCE+PUBLIC,host_public,PUBLIC);
    BCryptBuffer parts[4]={
        {(ULONG)sizeof(BCRYPT_SHA256_ALGORITHM),KDF_HASH_ALGORITHM,(PVOID)BCRYPT_SHA256_ALGORITHM},
        {XCX_NATIVE_NET_KEY_BYTES,KDF_HMAC_KEY,n->key},
        {5,KDF_SECRET_PREPEND,(PVOID)"XCXO1"},
        {sizeof transcript,KDF_SECRET_APPEND,transcript}};
    BCryptBufferDesc list={BCRYPTBUFFER_VERSION,4,parts};
    *tx=*rx=NULL;
    /* The import refuses a point that is not on the curve. */
    if(BCRYPT_SUCCESS(BCryptImportKeyPair(n->ecdh,NULL,BCRYPT_ECCPUBLIC_BLOB,&theirs,blob,sizeof blob,0)) &&
       BCRYPT_SUCCESS(BCryptSecretAgreement(n->pair,theirs,&secret,0)) &&
       BCRYPT_SUCCESS(BCryptDeriveKey(secret,BCRYPT_KDF_HMAC,&list,master,sizeof master,&size,0)) && size==32 &&
       hmac(n,master,"g2h",g2h) && hmac(n,master,"h2g",h2g) &&
       BCRYPT_SUCCESS(BCryptGenerateSymmetricKey(n->aes,tx,NULL,0,n->role==2?g2h:h2g,32,0)) &&
       BCRYPT_SUCCESS(BCryptGenerateSymmetricKey(n->aes,rx,NULL,0,n->role==2?h2g:g2h,32,0)))ok=1;
    if(!ok){if(*tx)BCryptDestroyKey(*tx);if(*rx)BCryptDestroyKey(*rx);*tx=*rx=NULL;}
    if(secret)BCryptDestroySecret(secret);
    if(theirs)BCryptDestroyKey(theirs);
    SecureZeroMemory(master,sizeof master);SecureZeroMemory(g2h,sizeof g2h);SecureZeroMemory(h2g,sizeof h2g);
    return ok;
}
/* AES-256-GCM. sender is the role (1 host, 2 guest) whose key and counter these are. */
static void gcm(BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO *info,unsigned char *iv,unsigned sender,uint64_t counter,
                const unsigned char *aad,size_t aad_size,unsigned char *tag){
    BCRYPT_INIT_AUTH_MODE_INFO(*info);
    iv[0]=(unsigned char)sender;iv[1]=iv[2]=iv[3]=0;put64(iv+4,counter);
    info->pbNonce=iv;info->cbNonce=12;info->pbAuthData=(PUCHAR)aad;info->cbAuthData=(ULONG)aad_size;
    info->pbTag=tag;info->cbTag=TAG;
}
static int seal(BCRYPT_KEY_HANDLE key,unsigned sender,uint64_t counter,const unsigned char *aad,size_t aad_size,
                const unsigned char *plain,size_t size,unsigned char *cipher,unsigned char *tag){
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;unsigned char iv[12];ULONG done=0;
    gcm(&info,iv,sender,counter,aad,aad_size,tag);
    return BCRYPT_SUCCESS(BCryptEncrypt(key,(PUCHAR)plain,(ULONG)size,&info,NULL,0,cipher,(ULONG)size,&done,0)) && done==size;
}
static int unseal(BCRYPT_KEY_HANDLE key,unsigned sender,uint64_t counter,const unsigned char *aad,size_t aad_size,
                  const unsigned char *cipher,size_t size,unsigned char *plain,const unsigned char *tag){
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;unsigned char iv[12],copy[TAG];ULONG done=0;
    memcpy(copy,tag,TAG);gcm(&info,iv,sender,counter,aad,aad_size,copy);
    return BCRYPT_SUCCESS(BCryptDecrypt(key,(PUCHAR)cipher,(ULONG)size,&info,NULL,0,plain,(ULONG)size,&done,0)) && done==size;
}
static void forget_connection(XcxNativeNet *n){
    if(n->tx)BCryptDestroyKey(n->tx);
    if(n->rx)BCryptDestroyKey(n->rx);
    n->tx=n->rx=NULL;
}
static void begin_connection(XcxNativeNet *n){
    n->tx_counter=0;n->rx_top=0;n->rx_seen=0;n->rx_unique=0;
    n->service_tx=n->service_rx=n->service_acknowledged=0;n->service_count=0;
    memset(n->halves,0,sizeof n->halves);n->peer_clock_set=0;
    n->state=XCX_NATIVE_NET_ESTABLISHED;
}
XcxNativeNet *xcx_native_net_create(unsigned role,const unsigned char *key,XcxNativeNetSend send,void *context){
    return xcx_native_net_create_link(role,key,send,context,XCX_NATIVE_NET_LINK_CNG);
}
int xcx_native_net_link_available(unsigned link){
#ifdef XCX_HAVE_MBEDTLS
    return link==XCX_NATIVE_NET_LINK_CNG || link==XCX_NATIVE_NET_LINK_DTLS;
#else
    return link==XCX_NATIVE_NET_LINK_CNG;
#endif
}
XcxNativeNet *xcx_native_net_create_link(unsigned role,const unsigned char *key,XcxNativeNetSend send,void *context,unsigned link){
    if((role!=1 && role!=2) || !send || !xcx_native_net_link_available(link))return NULL;
    XcxNativeNet *n=calloc(1,sizeof *n);if(!n)return NULL;
    n->role=role;n->send=send;n->context=context;
    if(!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&n->ecdh,BCRYPT_ECDH_P256_ALGORITHM,NULL,0)) ||
       !BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&n->aes,BCRYPT_AES_ALGORITHM,NULL,0)) ||
       !BCRYPT_SUCCESS(BCryptSetProperty(n->aes,BCRYPT_CHAINING_MODE,(PUCHAR)BCRYPT_CHAIN_MODE_GCM,sizeof(BCRYPT_CHAIN_MODE_GCM),0)) ||
       !BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&n->hmac,BCRYPT_SHA256_ALGORITHM,NULL,BCRYPT_ALG_HANDLE_HMAC_FLAG)) ||
       !ephemeral(n)){xcx_native_net_destroy(n);return NULL;}
#ifdef XCX_HAVE_MBEDTLS
    if(link==XCX_NATIVE_NET_LINK_DTLS && !dtls_create(n)){xcx_native_net_destroy(n);return NULL;}
#endif
    (void)xcx_native_net_configure(n,key,0,0);
    return n;
}
void xcx_native_net_destroy(XcxNativeNet *n){
    if(!n)return;
    forget_connection(n);
#ifdef XCX_HAVE_MBEDTLS
    dtls_free(n);
#endif
    if(n->pair)BCryptDestroyKey(n->pair);
    if(n->ecdh)BCryptCloseAlgorithmProvider(n->ecdh,0);
    if(n->aes)BCryptCloseAlgorithmProvider(n->aes,0);
    if(n->hmac)BCryptCloseAlgorithmProvider(n->hmac,0);
    SecureZeroMemory(n,sizeof *n);free(n);
}
int xcx_native_net_configure(XcxNativeNet *n,const unsigned char *key,uint32_t address,uint16_t port){
    if(!n || n->state==XCX_NATIVE_NET_ESTABLISHED)return 0;
    if(key){memcpy(n->key,key,sizeof n->key);n->have_key=1;n->refusals=0;n->refuse_until_ms=0;}
    if(address && port){n->address=address;n->port=port;}
    forget_connection(n);
    if(!ephemeral(n))return 0;
#ifdef XCX_HAVE_MBEDTLS
    if(n->dtls && !dtls_reset(n))return 0;
#endif
    n->call_ms=n->proof_ms=n->open_ms=0;n->stats.answers=0;
    n->state=!n->have_key?XCX_NATIVE_NET_IDLE:n->role==1?XCX_NATIVE_NET_LISTENING:
        n->address?XCX_NATIVE_NET_CALLING:XCX_NATIVE_NET_IDLE;
    return 1;
}
int xcx_native_net_established(const XcxNativeNet *n){return n && n->state==XCX_NATIVE_NET_ESTABLISHED;}
void xcx_native_net_stats(const XcxNativeNet *n,XcxNativeNetStats *s){
    if(!s)return;
    memset(s,0,sizeof *s);if(!n)return;
    *s=n->stats;s->state=n->state;s->link=n->dtls?XCX_NATIVE_NET_LINK_DTLS:XCX_NATIVE_NET_LINK_CNG;s->peer_address=n->address;s->peer_port=n->port;
    s->missing=n->rx_top>n->rx_unique?n->rx_top-n->rx_unique:0;
}

/* One data message as one or two datagrams. */
static int transmit(XcxNativeNet *n,uint64_t now,uint32_t service_sequence,const unsigned char *inner,size_t size){
    unsigned char message[MESSAGE],datagram[XCX_NATIVE_NET_DATAGRAM];
    if(size>XCX_NATIVE_NET_INNER)return 0;
    put32(message,n->service_rx);put32(message+4,service_sequence);put32(message+8,(uint32_t)now);
    put32(message+12,n->peer_clock_set?n->peer_clock+(uint32_t)(now-n->peer_clock_at):0);
    memcpy(message+PREFIX,inner,size);size+=PREFIX;
#ifdef XCX_HAVE_MBEDTLS
    if(n->dtls)return dtls_transmit(n,message,size);
#endif
    unsigned parts=size>PART?2:1;size_t offset=0;
    for(unsigned i=0;i<parts;i++){
        size_t piece=parts==1?size:i?size-PART:PART;
        if(n->tx_counter==UINT64_MAX)return 0;
        memset(datagram,0,HEAD);head(datagram,T_DATA);datagram[4]=(unsigned char)(i<<4|parts);
        put64(datagram+8,++n->tx_counter);
        if(!seal(n->tx,n->role,n->tx_counter,datagram,HEAD,message+offset,piece,datagram+HEAD,datagram+HEAD+piece))return 0;
        if(!out(n,datagram,HEAD+piece+TAG,n->address,n->port))return 0;
        offset+=piece;
    }
    return 1;
}
int xcx_native_net_send(XcxNativeNet *n,uint64_t now,const unsigned char *inner,size_t size,int service){
    if(!n || !inner || !size || size>XCX_NATIVE_NET_INNER)return 0;
    if(n->state!=XCX_NATIVE_NET_ESTABLISHED)return !service;
    uint32_t sequence=0;
    if(service){
        if(n->service_count==SERVICE_QUEUE || n->service_tx==UINT32_MAX)return 0;
        Service *s=&n->service[n->service_count++];
        s->sequence=sequence=++n->service_tx;s->sent_ms=now;s->size=size;memcpy(s->bytes,inner,size);
    }
    return transmit(n,now,sequence,inner,size);
}
static void call(XcxNativeNet *n){
    unsigned char b[100]={0};head(b,T_CALL);memcpy(b+4,n->nonce,NONCE);memcpy(b+20,n->public,PUBLIC);
    (void)out(n,b,sizeof b,n->address,n->port);
}
int xcx_native_net_tick(XcxNativeNet *n,uint64_t now){
    if(!n)return 0;
#ifdef XCX_HAVE_MBEDTLS
    if(n->dtls)dtls_tick(n,now);
#endif
    if(!n->dtls && (n->state==XCX_NATIVE_NET_CALLING || n->state==XCX_NATIVE_NET_PROVING)){
        /* While proving, the call is repeated too (more slowly): a host that
           was restarted answers with a new nonce and the proof starts over. */
        if(!n->call_ms || now-n->call_ms>=(n->state==XCX_NATIVE_NET_CALLING?500u:2000u)){n->call_ms=now;call(n);}
        if(n->state==XCX_NATIVE_NET_PROVING && now-n->proof_ms>=500){
            n->proof_ms=now;(void)out(n,n->proof,sizeof n->proof,n->address,n->port);
        }
    } else if(n->state==XCX_NATIVE_NET_LISTENING && n->address && (!n->open_ms || now-n->open_ms>=500)){
        unsigned char b[4];head(b,T_OPEN);n->open_ms=now;(void)out(n,b,sizeof b,n->address,n->port);
    } else if(n->state==XCX_NATIVE_NET_ESTABLISHED){
        uint64_t wait=2*(uint64_t)n->stats.rtt_ms+4*(uint64_t)n->stats.jitter_ms+100;
        if(wait>1000)wait=1000;
        for(unsigned i=0;i<n->service_count;i++){
            Service *s=&n->service[i];
            if(now-s->sent_ms<wait)continue;
            s->sent_ms=now;count(&n->stats.service_resent);
            if(!transmit(n,now,s->sequence,s->bytes,s->size))return 0;
        }
    }
    return 1;
}
/* Replay window over the last 64 counters. check does not change it. */
static int fresh(const XcxNativeNet *n,uint64_t counter){
    if(!counter)return 0;
    if(counter>n->rx_top)return 1;
    uint64_t back=n->rx_top-counter;
    return back<64 && !(n->rx_seen>>back&1);
}
static void seen(XcxNativeNet *n,uint64_t counter){
    if(counter>n->rx_top){
        uint64_t step=counter-n->rx_top;
        n->rx_seen=step>=64?0:n->rx_seen<<step;n->rx_seen|=1;n->rx_top=counter;
    } else n->rx_seen|=UINT64_C(1)<<(n->rx_top-counter);
    count(&n->rx_unique);
}
static void measure(XcxNativeNet *n,uint64_t now,const unsigned char *message){
    uint32_t acknowledged=get32(message),clock=get32(message+8),echo=get32(message+12);
    if(acknowledged>n->service_acknowledged && acknowledged<=n->service_tx){
        n->service_acknowledged=acknowledged;unsigned kept=0;
        for(unsigned i=0;i<n->service_count;i++)
            if(n->service[i].sequence>acknowledged){if(kept!=i)n->service[kept]=n->service[i];kept++;}
        n->service_count=kept;
    }
    n->peer_clock=clock;n->peer_clock_at=now;n->peer_clock_set=1;
    if(echo){
        uint32_t rtt=(uint32_t)now-echo;
        if(rtt<60000){
            if(!n->stats.rtt_ms){n->stats.rtt_ms=rtt?rtt:1;}
            else {
                uint32_t difference=rtt>n->stats.rtt_ms?rtt-n->stats.rtt_ms:n->stats.rtt_ms-rtt;
                n->stats.jitter_ms=(3*n->stats.jitter_ms+difference)/4;
                n->stats.rtt_ms=(7*n->stats.rtt_ms+rtt)/8;if(!n->stats.rtt_ms)n->stats.rtt_ms=1;
            }
        }
    }
}
static int data(XcxNativeNet *n,uint64_t now,uint32_t address,uint16_t port,const unsigned char *b,size_t size,
                unsigned char *result,size_t *result_size,uint32_t *service_sequence){
    if(n->state!=XCX_NATIVE_NET_ESTABLISHED || size<HEAD+TAG+1 || size>XCX_NATIVE_NET_DATAGRAM ||
       b[5] || b[6] || b[7]){count(&n->stats.foreign);return 0;}
    unsigned parts=b[4]&15,index=b[4]>>4;uint64_t counter=get64(b+8);size_t piece=size-HEAD-TAG;
    if(!parts || parts>2 || index>=parts || counter<=index || (parts==2 && index==0 && piece!=PART)){count(&n->stats.foreign);return 0;}
    if(!fresh(n,counter)){count(&n->stats.replayed);return 0;}
    unsigned char plain[PART];
    if(!unseal(n->rx,3-n->role,counter,b,HEAD,b+HEAD,piece,plain,b+HEAD+piece)){count(&n->stats.unauthentic);return 0;}
    return part(n,now,address,port,parts,index,counter,plain,piece,result,result_size,service_sequence);
}
/* One authentic part of a data message, by either link. */
static int part(XcxNativeNet *n,uint64_t now,uint32_t address,uint16_t port,unsigned parts,unsigned index,uint64_t counter,
                const unsigned char *plain,size_t piece,unsigned char *result,size_t *result_size,uint32_t *service_sequence){
    unsigned char message[MESSAGE];size_t length;
    if(piece>PART)return 0;
    seen(n,counter);
    /* The peer is wherever its newest authentic datagram came from. */
    if(counter==n->rx_top){n->address=address;n->port=port;}
    if(parts==1){memcpy(message,plain,piece);length=piece;}
    else {
        uint64_t base=counter-index;Half *h=NULL,*spare=NULL;
        for(unsigned i=0;i<HALVES && !h;i++)if(n->halves[i].have && n->halves[i].base==base)h=&n->halves[i];
        if(!h){
            /* An empty place, else the one that has waited longest. */
            for(unsigned i=0;i<HALVES;i++){
                Half *c=&n->halves[i];
                if(!spare || (!c->have && spare->have) || (!c->have==!spare->have && c->at<spare->at))spare=c;
            }
            if(spare->have)count(&n->stats.incomplete);
            h=spare;h->have=0;h->base=base;
        }
        h->at=now;h->have|=1u<<index;h->size[index]=piece;memcpy(h->bytes[index],plain,piece);
        if(h->have!=3)return 0;
        length=h->size[0]+h->size[1];h->have=0;
        if(length>MESSAGE)return 0;
        memcpy(message,h->bytes[0],h->size[0]);memcpy(message+h->size[0],h->bytes[1],h->size[1]);
    }
    if(length<=PREFIX)return 0;
    count(&n->stats.messages_received);measure(n,now,message);
    uint32_t sequence=get32(message+4);
    if(sequence){
        /* Messaging datagrams: once each and in order. One that is early is
           dropped; its sender repeats it until it is acknowledged. */
        if(sequence!=n->service_rx+1)return 0;
        n->service_rx=sequence;
    }
    *service_sequence=sequence;*result_size=length-PREFIX;memcpy(result,message+PREFIX,length-PREFIX);
    return 1;
}
int xcx_native_net_receive(XcxNativeNet *n,uint64_t now,uint32_t address,uint16_t port,
                           const unsigned char *b,size_t size,unsigned char *result,size_t *result_size,uint32_t *service_sequence){
    if(result_size)*result_size=0;
    if(service_sequence)*service_sequence=0;
    if(!n || !b || !result || !result_size || !service_sequence)return 0;
    count(&n->stats.datagrams_received);
#ifdef XCX_HAVE_MBEDTLS
    if(n->dtls){
        /* A DTLS record starts with its content type (20 to 25); 'X' is the other link and the NAT opener. */
        if(size>=13 && b[0]>=20 && b[0]<=25)return dtls_receive(n,now,address,port,b,size,result,result_size,service_sequence);
        if(!(size==4 && b[0]=='X' && b[1]=='O' && b[2]==1 && b[3]==T_OPEN)){count(&n->stats.foreign);return 0;}
        /* The host's opener came from the host's address but another port: its router gives every destination
           its own port (symmetric NAT), so the port the host was seen at elsewhere is not the one that leads to
           it from here. The guest calls the port the opener came from. Only before any answer, and only for
           the address it was given: a forged opener can at most delay the call until the next real one. */
        if(n->role==2 && n->state==XCX_NATIVE_NET_CALLING && address==n->address && port!=n->port && port){
            n->port=port;(void)dtls_reset(n);
        }
        return 0;
    }
#endif
    if(size<4 || b[0]!='X' || b[1]!='O' || b[2]!=1){count(&n->stats.foreign);return 0;}
    unsigned type=b[3];
    if(type==T_DATA)return data(n,now,address,port,b,size,result,result_size,service_sequence);
    if(type==T_OPEN)return 0;
    if(!n->have_key){count(&n->stats.foreign);return 0;}
    if(type==T_CALL && n->role==1 && size==100 && n->state==XCX_NATIVE_NET_LISTENING){
        /* At most 20 answers a second, whoever asks. */
        if(now-n->answer_window_ms>=1000){n->answer_window_ms=now;n->answers_in_window=0;}
        if(n->answers_in_window>=20)return 0;
        n->answers_in_window++;
        unsigned char a[100];head(a,T_ANSWER);memcpy(a+4,b+4,NONCE);memcpy(a+20,n->nonce,NONCE);memcpy(a+36,n->public,PUBLIC);
        (void)out(n,a,sizeof a,address,port);return 0;
    }
    if(type==T_ANSWER && n->role==2 && size==100 &&
       (n->state==XCX_NATIVE_NET_CALLING || n->state==XCX_NATIVE_NET_PROVING) && !memcmp(b+4,n->nonce,NONCE)){
        count(&n->stats.answers);
        if(n->state==XCX_NATIVE_NET_PROVING && !memcmp(b+20,n->host_nonce,NONCE))return 0;
        BCRYPT_KEY_HANDLE tx,rx;
        if(!derive(n,b+36,n->nonce,b+20,n->public,b+36,&tx,&rx)){count(&n->stats.foreign);return 0;}
        forget_connection(n);n->tx=tx;n->rx=rx;
        memcpy(n->guest_nonce,n->nonce,NONCE);memcpy(n->host_nonce,b+20,NONCE);
        head(n->proof,T_PROOF);memcpy(n->proof+4,n->nonce,NONCE);memcpy(n->proof+20,b+20,NONCE);memcpy(n->proof+36,n->public,PUBLIC);
        if(!seal(n->tx,2,0,n->proof,100,NULL,0,NULL,n->proof+100))return 0;
        n->state=XCX_NATIVE_NET_PROVING;n->proof_ms=now;n->address=address;n->port=port;
        (void)out(n,n->proof,sizeof n->proof,address,port);return 0;
    }
    if(type==T_PROOF && n->role==1 && size==116){
        if(n->state==XCX_NATIVE_NET_ESTABLISHED){
            /* The welcome was lost: the same guest repeats its proof. */
            if(!memcmp(b+4,n->guest_nonce,NONCE) && !memcmp(b+20,n->host_nonce,NONCE) && !n->rx_top){
                unsigned char w[52];head(w,T_WELCOME);memcpy(w+4,n->guest_nonce,NONCE);memcpy(w+20,n->host_nonce,NONCE);
                if(seal(n->tx,1,0,w,36,NULL,0,NULL,w+36))(void)out(n,w,sizeof w,address,port);
            }
            return 0;
        }
        if(n->state!=XCX_NATIVE_NET_LISTENING || memcmp(b+20,n->nonce,NONCE) || now<n->refuse_until_ms)return 0;
        BCRYPT_KEY_HANDLE tx,rx;unsigned char none[1];
        int ok=derive(n,b+36,b+4,n->nonce,b+36,n->public,&tx,&rx);
        if(ok && !unseal(rx,2,0,b,100,NULL,0,none,b+100)){BCryptDestroyKey(tx);BCryptDestroyKey(rx);ok=0;}
        if(!ok){
            /* Each failed proof doubles the wait before the next is looked at
               (250 ms up to 32 s), so a password cannot be guessed quickly. */
            count(&n->stats.refused_joins);
            n->refuse_until_ms=now+(UINT64_C(250)<<(n->refusals<7?n->refusals:7));if(n->refusals<7)n->refusals++;
            unsigned char r[20];head(r,T_REFUSAL);memcpy(r+4,b+4,NONCE);(void)out(n,r,sizeof r,address,port);
            return 0;
        }
        forget_connection(n);n->tx=tx;n->rx=rx;
        memcpy(n->guest_nonce,b+4,NONCE);memcpy(n->host_nonce,n->nonce,NONCE);
        n->address=address;n->port=port;n->refusals=0;begin_connection(n);
        unsigned char w[52];head(w,T_WELCOME);memcpy(w+4,n->guest_nonce,NONCE);memcpy(w+20,n->host_nonce,NONCE);
        if(seal(n->tx,1,0,w,36,NULL,0,NULL,w+36))(void)out(n,w,sizeof w,address,port);
        (void)ephemeral(n); /* this pair is spent */
        return 0;
    }
    if(type==T_WELCOME && n->role==2 && size==52 && n->state==XCX_NATIVE_NET_PROVING &&
       !memcmp(b+4,n->guest_nonce,NONCE) && !memcmp(b+20,n->host_nonce,NONCE)){
        unsigned char none[1];
        if(!unseal(n->rx,1,0,b,36,NULL,0,none,b+36)){count(&n->stats.unauthentic);return 0;}
        n->address=address;n->port=port;begin_connection(n);
        (void)ephemeral(n);
        return 0;
    }
    if(type==T_REFUSAL && n->role==2 && size==20 && n->state==XCX_NATIVE_NET_PROVING && !memcmp(b+4,n->guest_nonce,NONCE)){
        n->state=XCX_NATIVE_NET_REFUSED;return 0;
    }
    count(&n->stats.foreign);return 0;
}
#else
struct XcxNativeNet { int unavailable; };
XcxNativeNet *xcx_native_net_create(unsigned r,const unsigned char *k,XcxNativeNetSend s,void *c){(void)r;(void)k;(void)s;(void)c;return NULL;}
void xcx_native_net_destroy(XcxNativeNet *n){(void)n;}
int xcx_native_net_configure(XcxNativeNet *n,const unsigned char *k,uint32_t a,uint16_t p){(void)n;(void)k;(void)a;(void)p;return 0;}
int xcx_native_net_tick(XcxNativeNet *n,uint64_t now){(void)n;(void)now;return 0;}
int xcx_native_net_receive(XcxNativeNet *n,uint64_t now,uint32_t a,uint16_t p,const unsigned char *b,size_t s,
                           unsigned char *o,size_t *os,uint32_t *q){(void)n;(void)now;(void)a;(void)p;(void)b;(void)s;(void)o;(void)os;(void)q;return 0;}
int xcx_native_net_send(XcxNativeNet *n,uint64_t now,const unsigned char *i,size_t s,int v){(void)n;(void)now;(void)i;(void)s;(void)v;return 0;}
int xcx_native_net_established(const XcxNativeNet *n){(void)n;return 0;}
XcxNativeNet *xcx_native_net_create_link(unsigned r,const unsigned char *k,XcxNativeNetSend s,void *c,unsigned l){(void)r;(void)k;(void)s;(void)c;(void)l;return NULL;}
int xcx_native_net_link_available(unsigned link){(void)link;return 0;}
void xcx_native_net_stats(const XcxNativeNet *n,XcxNativeNetStats *s){(void)n;if(s)memset(s,0,sizeof *s);}
#endif
