/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Mbed TLS authentication backend for the unmodified iperf3 3.20 protocol
 * and command-line code.  This implements the small EVP_PKEY surface exposed
 * by iperf3 without attempting to emulate OpenSSL itself.
 */

#include "iperf_config.h"

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include <mbedtls/base64.h>
#include <mbedtls/entropy.h>
#include <mbedtls/error.h>
#include <mbedtls/pk.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/rsa.h>
#include <mbedtls/sha256.h>
#include <psa/crypto.h>

#include <openssl/err.h>
#include <openssl/evp.h>

#include "iperf_auth.h"

#define AUTH_FILE_LIMIT (1024U * 1024U)
#define AUTH_ERROR_TEXT_LENGTH 160

struct iperf_mbedtls_evp_pkey_st {
    mbedtls_pk_context context;
    pthread_mutex_t lock;
};

const char *auth_text_format = "user: %s\npwd:  %s\nts:   %" PRId64;

/* iperf only asks for the most recent key-loading error on the CLI thread. */
static unsigned long auth_last_error;

static void
auth_set_error(int error)
{
    if (error < 0)
        auth_last_error = (unsigned long) -(long) error;
    else
        auth_last_error = (unsigned long) error;
}

unsigned long
ERR_get_error(void)
{
    unsigned long error = auth_last_error;

    auth_last_error = 0;
    return error;
}

char *
ERR_error_string(unsigned long error, char *buffer)
{
    static char fallback[AUTH_ERROR_TEXT_LENGTH];
    char *text = buffer ? buffer : fallback;

    if (error == 0) {
        snprintf(text, AUTH_ERROR_TEXT_LENGTH, "no cryptographic error");
        return text;
    }
    mbedtls_strerror(-(int) error, text, AUTH_ERROR_TEXT_LENGTH);
    return text;
}

static int
auth_random(void *private, unsigned char *output, size_t length)
{
    size_t offset = 0;

    (void) private;
    while (offset < length) {
        ssize_t result = getrandom(output + offset, length - offset, 0);

        if (result < 0) {
            if (errno == EINTR)
                continue;
            return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
        }
        if (result == 0)
            return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
        offset += (size_t) result;
    }
    return 0;
}

static int
auth_is_pem(const unsigned char *data, size_t length)
{
    static const char marker[] = "-----BEGIN ";

    return length >= sizeof(marker) - 1 &&
        memcmp(data, marker, sizeof(marker) - 1) == 0;
}

static unsigned char *
auth_read_file(const char *path, size_t *length)
{
    FILE *file;
    unsigned char *data;
    long end;
    size_t bytes;

    if (!path || !length)
        return NULL;
    file = fopen(path, "rb");
    if (!file)
        return NULL;
    if (fseek(file, 0, SEEK_END) < 0 || (end = ftell(file)) < 0 ||
        (unsigned long) end > AUTH_FILE_LIMIT || fseek(file, 0, SEEK_SET) < 0) {
        fclose(file);
        return NULL;
    }
    bytes = (size_t) end;
    data = malloc(bytes + 1);
    if (!data) {
        fclose(file);
        return NULL;
    }
    if (bytes && fread(data, 1, bytes, file) != bytes) {
        free(data);
        fclose(file);
        return NULL;
    }
    data[bytes] = '\0';
    fclose(file);
    *length = bytes;
    return data;
}

static unsigned char *
auth_base64_decode(const char *input, size_t *length)
{
    unsigned char *output;
    size_t needed = 0;
    size_t written = 0;
    int result;

    if (!input || !length)
        return NULL;
    result = mbedtls_base64_decode(NULL, 0, &needed,
        (const unsigned char *) input, strlen(input));
    if (result != 0 && result != MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL) {
        auth_set_error(result);
        return NULL;
    }
    output = malloc(needed + 1);
    if (!output)
        return NULL;
    result = mbedtls_base64_decode(output, needed, &written,
        (const unsigned char *) input, strlen(input));
    if (result != 0) {
        auth_set_error(result);
        free(output);
        return NULL;
    }
    output[written] = '\0';
    *length = written;
    return output;
}

static int
auth_base64_encode(const unsigned char *input, size_t length, char **output)
{
    unsigned char *encoded;
    size_t needed = 0;
    size_t written = 0;
    int result;

    if (!input || !output)
        return -1;
    result = mbedtls_base64_encode(NULL, 0, &needed, input, length);
    if (result != 0 && result != MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL) {
        auth_set_error(result);
        return -1;
    }
    encoded = malloc(needed + 1);
    if (!encoded)
        return -1;
    result = mbedtls_base64_encode(encoded, needed, &written, input, length);
    if (result != 0) {
        auth_set_error(result);
        free(encoded);
        return -1;
    }
    encoded[written] = '\0';
    *output = (char *) encoded;
    return 0;
}

static EVP_PKEY *
auth_parse_key(const unsigned char *data, size_t length, int private_key)
{
    EVP_PKEY *key;
    size_t parse_length;
    int result;

    if (!data || length == 0)
        return NULL;
    if (psa_crypto_init() != PSA_SUCCESS) {
        auth_set_error(MBEDTLS_ERR_PK_FEATURE_UNAVAILABLE);
        return NULL;
    }
    key = calloc(1, sizeof(*key));
    if (!key)
        return NULL;
    mbedtls_pk_init(&key->context);
    if (pthread_mutex_init(&key->lock, NULL) != 0) {
        free(key);
        return NULL;
    }
    parse_length = length + (auth_is_pem(data, length) ? 1 : 0);
    if (private_key)
        result = mbedtls_pk_parse_key(&key->context, data, parse_length,
            NULL, 0, auth_random, NULL);
    else
        result = mbedtls_pk_parse_public_key(&key->context, data, parse_length);
    if (result == 0 && !mbedtls_pk_can_do(&key->context, MBEDTLS_PK_RSA))
        result = MBEDTLS_ERR_PK_TYPE_MISMATCH;
    if (result != 0) {
        auth_set_error(result);
        mbedtls_pk_free(&key->context);
        pthread_mutex_destroy(&key->lock);
        free(key);
        return NULL;
    }
    return key;
}

static EVP_PKEY *
auth_load_key_file(const char *path, int private_key)
{
    unsigned char *data;
    EVP_PKEY *key;
    size_t length;

    data = auth_read_file(path, &length);
    if (!data) {
        auth_set_error(MBEDTLS_ERR_PK_FILE_IO_ERROR);
        return NULL;
    }
    key = auth_parse_key(data, length, private_key);
    mbedtls_platform_zeroize(data, length);
    free(data);
    return key;
}

static EVP_PKEY *
auth_load_key_base64(const char *input, int private_key)
{
    unsigned char *data;
    EVP_PKEY *key;
    size_t length;

    data = auth_base64_decode(input, &length);
    if (!data)
        return NULL;
    key = auth_parse_key(data, length, private_key);
    mbedtls_platform_zeroize(data, length);
    free(data);
    return key;
}

EVP_PKEY *
load_pubkey_from_file(const char *file)
{
    return auth_load_key_file(file, 0);
}

EVP_PKEY *
load_pubkey_from_base64(const char *buffer)
{
    return auth_load_key_base64(buffer, 0);
}

EVP_PKEY *
load_privkey_from_file(const char *file)
{
    return auth_load_key_file(file, 1);
}

EVP_PKEY *
load_privkey_from_base64(const char *buffer)
{
    return auth_load_key_base64(buffer, 1);
}

void
EVP_PKEY_free(EVP_PKEY *key)
{
    if (!key)
        return;
    mbedtls_pk_free(&key->context);
    pthread_mutex_destroy(&key->lock);
    mbedtls_platform_zeroize(key, sizeof(*key));
    free(key);
}

int
test_load_pubkey_from_file(const char *file)
{
    EVP_PKEY *key = load_pubkey_from_file(file);

    if (!key)
        return -1;
    EVP_PKEY_free(key);
    return 0;
}

int
test_load_private_key_from_file(const char *file)
{
    EVP_PKEY *key = load_privkey_from_file(file);

    if (!key)
        return -1;
    EVP_PKEY_free(key);
    return 0;
}

static int
auth_crypt(EVP_PKEY *key, int decrypt, int use_pkcs1_padding,
    const unsigned char *input, size_t input_length,
    unsigned char **output, size_t *output_length)
{
    mbedtls_rsa_context *rsa;
    unsigned char *buffer;
    size_t key_length;
    size_t written = 0;
    int result;

    if (!key || !input || !output || !output_length)
        return -1;
    key_length = mbedtls_pk_get_len(&key->context);
    if (key_length == 0)
        return -1;
    buffer = malloc(key_length + (decrypt ? 1 : 0));
    if (!buffer)
        return -1;
    pthread_mutex_lock(&key->lock);
    rsa = mbedtls_pk_rsa(key->context);
    if (!rsa) {
        result = MBEDTLS_ERR_PK_TYPE_MISMATCH;
    } else {
        result = mbedtls_rsa_set_padding(rsa,
            use_pkcs1_padding ? MBEDTLS_RSA_PKCS_V15 : MBEDTLS_RSA_PKCS_V21,
            use_pkcs1_padding ? MBEDTLS_MD_NONE : MBEDTLS_MD_SHA1);
        if (result == 0 && decrypt)
            result = mbedtls_pk_decrypt(&key->context, input, input_length,
                buffer, &written, key_length, auth_random, NULL);
        else if (result == 0)
            result = mbedtls_pk_encrypt(&key->context, input, input_length,
                buffer, &written, key_length, auth_random, NULL);
    }
    pthread_mutex_unlock(&key->lock);
    if (result != 0) {
        auth_set_error(result);
        mbedtls_platform_zeroize(buffer, key_length);
        free(buffer);
        return -1;
    }
    if (decrypt)
        buffer[written] = '\0';
    *output = buffer;
    *output_length = written;
    return 0;
}

int
encode_auth_setting(const char *username, const char *password,
    EVP_PKEY *public_key, char **authtoken, int use_pkcs1_padding)
{
    unsigned char *encrypted = NULL;
    char *text;
    size_t encrypted_length = 0;
    size_t text_length;
    int result = -1;
    time_t now;

    if (!username || !password || !public_key || !authtoken)
        return -1;
    if (strlen(username) > SIZE_MAX - strlen(password) - 64)
        return -1;
    text_length = strlen(username) + strlen(password) + 64;
    text = malloc(text_length);
    if (!text)
        return -1;
    now = time(NULL);
    if (snprintf(text, text_length, auth_text_format, username, password,
        (int64_t) now) < 0)
        goto out;
    if (auth_crypt(public_key, 0, use_pkcs1_padding,
        (const unsigned char *) text, strlen(text),
        &encrypted, &encrypted_length) < 0)
        goto out;
    if (auth_base64_encode(encrypted, encrypted_length, authtoken) < 0)
        goto out;
    result = 0;
out:
    if (encrypted) {
        mbedtls_platform_zeroize(encrypted, encrypted_length);
        free(encrypted);
    }
    mbedtls_platform_zeroize(text, text_length);
    free(text);
    return result;
}

static int
auth_has_space(const char *text, size_t length)
{
    size_t i;

    for (i = 0; i < length; ++i) {
        if (text[i] == ' ' || text[i] == '\t' || text[i] == '\r' ||
            text[i] == '\n' || text[i] == '\f' || text[i] == '\v')
            return 1;
    }
    return 0;
}

static int
auth_parse_text(char *text, size_t length, char **username, char **password,
    time_t *timestamp)
{
    static const char user_prefix[] = "user: ";
    static const char password_prefix[] = "pwd:  ";
    static const char timestamp_prefix[] = "ts:   ";
    char *user_start;
    char *user_end;
    char *password_start;
    char *password_end;
    char *timestamp_start;
    char *end;
    long long value;

    if (length < sizeof(user_prefix) + sizeof(password_prefix) +
        sizeof(timestamp_prefix))
        return -1;
    if (memcmp(text, user_prefix, sizeof(user_prefix) - 1) != 0)
        return -1;
    user_start = text + sizeof(user_prefix) - 1;
    user_end = memchr(user_start, '\n', length - (size_t) (user_start - text));
    if (!user_end || user_end == user_start ||
        auth_has_space(user_start, (size_t) (user_end - user_start)))
        return -1;
    password_start = user_end + 1;
    if ((size_t) (password_start - text) + sizeof(password_prefix) - 1 > length ||
        memcmp(password_start, password_prefix, sizeof(password_prefix) - 1) != 0)
        return -1;
    password_start += sizeof(password_prefix) - 1;
    password_end = memchr(password_start, '\n',
        length - (size_t) (password_start - text));
    if (!password_end || password_end == password_start ||
        auth_has_space(password_start, (size_t) (password_end - password_start)))
        return -1;
    timestamp_start = password_end + 1;
    if ((size_t) (timestamp_start - text) + sizeof(timestamp_prefix) - 1 > length ||
        memcmp(timestamp_start, timestamp_prefix, sizeof(timestamp_prefix) - 1) != 0)
        return -1;
    timestamp_start += sizeof(timestamp_prefix) - 1;
    errno = 0;
    value = strtoll(timestamp_start, &end, 10);
    if (errno || end == timestamp_start || end != text + length || *end != '\0')
        return -1;
    *user_end = '\0';
    *password_end = '\0';
    *username = strdup(user_start);
    *password = strdup(password_start);
    if (!*username || !*password) {
        free(*username);
        free(*password);
        *username = NULL;
        *password = NULL;
        return -1;
    }
    *timestamp = (time_t) value;
    if ((long long) *timestamp != value) {
        free(*username);
        free(*password);
        *username = NULL;
        *password = NULL;
        return -1;
    }
    return 0;
}

int
decode_auth_setting(int enable_debug, const char *authtoken,
    EVP_PKEY *private_key, char **username, char **password, time_t *timestamp,
    int use_pkcs1_padding)
{
    unsigned char *encrypted = NULL;
    unsigned char *plaintext = NULL;
    size_t encrypted_length = 0;
    size_t plaintext_length = 0;
    int result = -1;

    if (!authtoken || !private_key || !username || !password || !timestamp)
        return -1;
    encrypted = auth_base64_decode(authtoken, &encrypted_length);
    if (!encrypted)
        goto out;
    if (auth_crypt(private_key, 1, use_pkcs1_padding,
        encrypted, encrypted_length, &plaintext, &plaintext_length) < 0)
        goto out;
    if (auth_parse_text((char *) plaintext, plaintext_length,
        username, password, timestamp) < 0)
        goto out;
    if (enable_debug) {
        printf("Auth Token Content:\n%s\n", plaintext);
        printf("Auth Token Credentials:\n--> %s %s\n", *username, *password);
    }
    result = 0;
out:
    if (plaintext) {
        mbedtls_platform_zeroize(plaintext, plaintext_length);
        free(plaintext);
    }
    if (encrypted) {
        mbedtls_platform_zeroize(encrypted, encrypted_length);
        free(encrypted);
    }
    return result;
}

static void
auth_sha256_hex(const char *text, char output[65])
{
    static const char digits[] = "0123456789abcdef";
    unsigned char digest[32];
    size_t i;

    mbedtls_sha256((const unsigned char *) text, strlen(text), digest, 0);
    for (i = 0; i < sizeof(digest); ++i) {
        output[i * 2] = digits[digest[i] >> 4];
        output[i * 2 + 1] = digits[digest[i] & 0x0f];
    }
    output[64] = '\0';
    mbedtls_platform_zeroize(digest, sizeof(digest));
}

static int
auth_hash_equal(const char *left, const char *right)
{
    unsigned char difference = 0;
    size_t i;

    if (strlen(right) != 64)
        return 0;
    for (i = 0; i < 64; ++i)
        difference |= (unsigned char) left[i] ^ (unsigned char) right[i];
    return difference == 0;
}

int
check_authentication(const char *username, const char *password,
    const time_t timestamp, const char *filename, int skew_threshold)
{
    char password_hash[65];
    char *salted;
    char *line = NULL;
    size_t line_size = 0;
    FILE *file;
    time_t now = time(NULL);
    int result = 3;

    if (!username || !password || !filename || skew_threshold < 0)
        return 3;
    if (timestamp > now) {
        if ((uintmax_t) timestamp - (uintmax_t) now >
            (uintmax_t) skew_threshold)
            return 1;
    } else if ((uintmax_t) now - (uintmax_t) timestamp >
        (uintmax_t) skew_threshold) {
        return 1;
    }
    if (strlen(username) > SIZE_MAX - strlen(password) - 4)
        return 3;
    salted = malloc(strlen(username) + strlen(password) + 3);
    if (!salted)
        return 3;
    snprintf(salted, strlen(username) + strlen(password) + 3,
        "{%s}%s", username, password);
    auth_sha256_hex(salted, password_hash);
    mbedtls_platform_zeroize(salted, strlen(salted));
    free(salted);

    file = fopen(filename, "r");
    if (!file) {
        mbedtls_platform_zeroize(password_hash, sizeof(password_hash));
        return 2;
    }
    while (getline(&line, &line_size, file) >= 0) {
        char *comma;
        char *stored_password;
        char *end;

        end = line + strlen(line);
        while (end > line && (end[-1] == '\n' || end[-1] == '\r'))
            *--end = '\0';
        if (line[0] == '\0' || line[0] == '#')
            continue;
        comma = strchr(line, ',');
        if (!comma)
            continue;
        *comma = '\0';
        stored_password = comma + 1;
        comma = strchr(stored_password, ',');
        if (comma)
            *comma = '\0';
        if (strcmp(username, line) == 0 &&
            auth_hash_equal(password_hash, stored_password)) {
            result = 0;
            break;
        }
    }
    if (line) {
        mbedtls_platform_zeroize(line, line_size);
        free(line);
    }
    fclose(file);
    mbedtls_platform_zeroize(password_hash, sizeof(password_hash));
    return result;
}

ssize_t
iperf_getpass(char **lineptr, size_t *size, FILE *stream)
{
    struct termios old_attributes;
    struct termios new_attributes;
    ssize_t length;
    char *text;
    size_t i;

    if (tcgetattr(fileno(stream), &old_attributes) != 0)
        return -1;
    new_attributes = old_attributes;
    new_attributes.c_lflag &= ~ECHO;
    if (tcsetattr(fileno(stream), TCSAFLUSH, &new_attributes) != 0)
        return -1;
    printf("Password: ");
    fflush(stdout);
    length = getline(lineptr, size, stream);
    (void) tcsetattr(fileno(stream), TCSAFLUSH, &old_attributes);
    printf("\n");
    if (length < 0)
        return length;
    text = *lineptr;
    for (i = 0; text[i] != '\0'; ++i) {
        if (text[i] == '\n' || text[i] == '\r') {
            text[i] = '\0';
            break;
        }
    }
    return length;
}
