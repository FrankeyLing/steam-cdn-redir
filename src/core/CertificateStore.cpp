#include "core/CertificateStore.h"

#include "core/Logger.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRandomGenerator>
#include <QSslCertificate>
#include <QSslKey>

#include <algorithm>

#ifdef Q_OS_WIN
#include <windows.h>
#include <wincrypt.h>
#endif

namespace
{
const QByteArray kSha256RsaOid = QByteArray::fromHex("2a864886f70d01010b");
const QByteArray kRsaEncryptionOid = QByteArray::fromHex("2a864886f70d010101");
const QByteArray kCommonNameOid = QByteArray::fromHex("550403");
const QByteArray kOrganizationOid = QByteArray::fromHex("55040a");
const QByteArray kBasicConstraintsOid = QByteArray::fromHex("551d13");
const QByteArray kKeyUsageOid = QByteArray::fromHex("551d0f");
const QByteArray kExtKeyUsageOid = QByteArray::fromHex("551d25");
const QByteArray kSubjectAltNameOid = QByteArray::fromHex("551d11");
const QByteArray kSubjectKeyIdOid = QByteArray::fromHex("551d0e");
const QByteArray kAuthorityKeyIdOid = QByteArray::fromHex("551d23");
const QByteArray kServerAuthOid = QByteArray::fromHex("2b06010505070301");

QByteArray derLength(int length)
{
    if (length < 0x80) {
        return QByteArray(1, static_cast<char>(length));
    }
    QByteArray bytes;
    int value = length;
    while (value > 0) {
        bytes.prepend(static_cast<char>(value & 0xFF));
        value >>= 8;
    }
    QByteArray result;
    result.append(static_cast<char>(0x80 | bytes.size()));
    result.append(bytes);
    return result;
}

QByteArray der(quint8 tag, const QByteArray &content)
{
    QByteArray result;
    result.append(static_cast<char>(tag));
    result.append(derLength(content.size()));
    result.append(content);
    return result;
}

QByteArray derSequence(const QList<QByteArray> &parts)
{
    QByteArray content;
    for (const QByteArray &part : parts) {
        content.append(part);
    }
    return der(0x30, content);
}

QByteArray derSet(const QList<QByteArray> &parts)
{
    QByteArray content;
    for (const QByteArray &part : parts) {
        content.append(part);
    }
    return der(0x31, content);
}

QByteArray derOid(const QByteArray &content)
{
    return der(0x06, content);
}

QByteArray derUtf8(const QString &text)
{
    return der(0x0C, text.toUtf8());
}

QByteArray derNull()
{
    return QByteArray::fromHex("0500");
}

QByteArray derBoolean(bool value)
{
    return QByteArray::fromHex(value ? "0101ff" : "010100");
}

QByteArray derOctetString(const QByteArray &content)
{
    return der(0x04, content);
}

QByteArray derBitString(const QByteArray &content, int unusedBits = 0)
{
    QByteArray payload;
    payload.append(static_cast<char>(unusedBits));
    payload.append(content);
    return der(0x03, payload);
}

/// Converts a big-endian unsigned integer byte string into a positive DER INTEGER.
QByteArray derUnsignedInteger(const QByteArray &bigEndian)
{
    int start = 0;
    while (start < bigEndian.size() - 1 && bigEndian.at(start) == '\0') {
        ++start;
    }
    QByteArray value = bigEndian.mid(start);
    if (value.isEmpty()) {
        value = QByteArray(1, '\0');
    }
    if (static_cast<quint8>(value.at(0)) & 0x80) {
        value.prepend('\0');
    }
    return der(0x02, value);
}

QByteArray derPositiveInteger(quint64 value)
{
    QByteArray bytes;
    do {
        bytes.prepend(static_cast<char>(value & 0xFF));
        value >>= 8;
    } while (value > 0);
    if (static_cast<quint8>(bytes.at(0)) & 0x80) {
        bytes.prepend('\0');
    }
    return der(0x02, bytes);
}

QByteArray derTime(const QDateTime &utc)
{
    const QDateTime time = utc.toUTC();
    if (time.date().year() < 2050) {
        return der(0x17, time.toString(QStringLiteral("yyMMddHHmmss'Z'")).toLatin1());
    }
    return der(0x18, time.toString(QStringLiteral("yyyyMMddHHmmss'Z'")).toLatin1());
}

QByteArray nameDer(const QString &commonName, const QString &organization)
{
    const QByteArray orgRdn = derSet({derSequence({derOid(kOrganizationOid), derUtf8(organization)})});
    const QByteArray cnRdn = derSet({derSequence({derOid(kCommonNameOid), derUtf8(commonName)})});
    return derSequence({orgRdn, cnRdn});
}

QByteArray algorithmIdentifier()
{
    return derSequence({derOid(kSha256RsaOid), derNull()});
}

QByteArray extension(const QByteArray &oid, bool critical, const QByteArray &value)
{
    QList<QByteArray> parts;
    parts.append(derOid(oid));
    if (critical) {
        parts.append(derBoolean(true));
    }
    parts.append(derOctetString(value));
    return derSequence(parts);
}

QByteArray pemEncode(const QByteArray &label, const QByteArray &derBytes)
{
    QByteArray result;
    result += "-----BEGIN " + label + "-----\n";
    const QByteArray base64 = derBytes.toBase64();
    for (int offset = 0; offset < base64.size(); offset += 64) {
        result += base64.mid(offset, 64) + '\n';
    }
    result += "-----END " + label + "-----\n";
    return result;
}

bool writeFile(const QString &path, const QByteArray &data, QString *error)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error) {
            *error = QStringLiteral("无法写入文件 %1: %2").arg(path, file.errorString());
        }
        return false;
    }
    if (file.write(data) != data.size()) {
        if (error) {
            *error = QStringLiteral("写入文件失败 %1").arg(path);
        }
        return false;
    }
    return true;
}

#ifdef Q_OS_WIN
/// Converts a little-endian CryptoAPI field into a big-endian DER INTEGER.
QByteArray littleFieldToInteger(const QByteArray &little)
{
    QByteArray big(little);
    std::reverse(big.begin(), big.end());
    return derUnsignedInteger(big);
}

struct CryptoKey
{
    HCRYPTPROV provider = 0;
    HCRYPTKEY key = 0;

    CryptoKey() = default;
    CryptoKey(const CryptoKey &) = delete;
    CryptoKey &operator=(const CryptoKey &) = delete;

    ~CryptoKey()
    {
        if (key) {
            CryptDestroyKey(key);
        }
        if (provider) {
            CryptReleaseContext(provider, 0);
        }
    }

    bool acquire(QString *error)
    {
        if (!CryptAcquireContextW(&provider, nullptr, nullptr, PROV_RSA_AES, CRYPT_VERIFYCONTEXT)) {
            if (error) {
                *error = QStringLiteral("打开 Windows 加密提供程序失败 (%1)").arg(GetLastError());
            }
            return false;
        }
        return true;
    }

    bool generate(QString *error)
    {
        if (!acquire(error)) {
            return false;
        }
        if (!CryptGenKey(provider, AT_KEYEXCHANGE, (2048u << 16) | CRYPT_EXPORTABLE, &key)) {
            if (error) {
                *error = QStringLiteral("生成 RSA 密钥失败 (%1)").arg(GetLastError());
            }
            return false;
        }
        return true;
    }

    bool importNative(const QByteArray &blob, QString *error)
    {
        if (!acquire(error)) {
            return false;
        }
        if (!CryptImportKey(provider, reinterpret_cast<const BYTE *>(blob.constData()),
                            static_cast<DWORD>(blob.size()), 0, 0, &key)) {
            if (error) {
                *error = QStringLiteral("导入 CA 私钥失败 (%1)").arg(GetLastError());
            }
            return false;
        }
        return true;
    }

    QByteArray exportBlob(DWORD type, QString *error) const
    {
        DWORD length = 0;
        if (!CryptExportKey(key, 0, type, 0, nullptr, &length)) {
            if (error) {
                *error = QStringLiteral("导出密钥失败 (%1)").arg(GetLastError());
            }
            return {};
        }
        QByteArray blob(int(length), Qt::Uninitialized);
        if (!CryptExportKey(key, 0, type, 0, reinterpret_cast<BYTE *>(blob.data()), &length)) {
            if (error) {
                *error = QStringLiteral("导出密钥数据失败 (%1)").arg(GetLastError());
            }
            return {};
        }
        blob.resize(int(length));
        return blob;
    }

    QByteArray signSha256(const QByteArray &data, QString *error) const
    {
        HCRYPTHASH hash = 0;
        if (!CryptCreateHash(provider, CALG_SHA_256, 0, 0, &hash)) {
            if (error) {
                *error = QStringLiteral("创建 SHA-256 哈希失败 (%1)").arg(GetLastError());
            }
            return {};
        }
        if (!CryptHashData(hash, reinterpret_cast<const BYTE *>(data.constData()),
                           static_cast<DWORD>(data.size()), 0)) {
            CryptDestroyHash(hash);
            if (error) {
                *error = QStringLiteral("计算证书哈希失败 (%1)").arg(GetLastError());
            }
            return {};
        }
        DWORD length = 0;
        if (!CryptSignHashW(hash, AT_KEYEXCHANGE, nullptr, 0, nullptr, &length)) {
            CryptDestroyHash(hash);
            if (error) {
                *error = QStringLiteral("计算证书签名失败 (%1)").arg(GetLastError());
            }
            return {};
        }
        QByteArray signature(int(length), Qt::Uninitialized);
        if (!CryptSignHashW(hash, AT_KEYEXCHANGE, nullptr, 0,
                            reinterpret_cast<BYTE *>(signature.data()), &length)) {
            CryptDestroyHash(hash);
            if (error) {
                *error = QStringLiteral("计算证书签名失败 (%1)").arg(GetLastError());
            }
            return {};
        }
        CryptDestroyHash(hash);
        signature.resize(int(length));
        // CryptoAPI returns RSA signatures in little-endian byte order.
        std::reverse(signature.begin(), signature.end());
        return signature;
    }
};

bool parsePublicBlob(const QByteArray &blob, QByteArray *modulusBig, QByteArray *exponentBig)
{
    if (blob.size() < 20) {
        return false;
    }
    const auto *bytes = reinterpret_cast<const unsigned char *>(blob.constData());
    const quint32 magic = quint32(bytes[8]) | (quint32(bytes[9]) << 8)
                          | (quint32(bytes[10]) << 16) | (quint32(bytes[11]) << 24);
    if (magic != 0x31415352u && magic != 0x32415352u) {
        return false;
    }
    const quint32 bitLength = quint32(bytes[12]) | (quint32(bytes[13]) << 8)
                              | (quint32(bytes[14]) << 16) | (quint32(bytes[15]) << 24);
    const int modulusLength = int(bitLength / 8);
    if (modulusLength <= 0 || 20 + modulusLength > blob.size()) {
        return false;
    }
    QByteArray modulus(blob.constData() + 20, modulusLength);
    std::reverse(modulus.begin(), modulus.end());
    *modulusBig = modulus;

    QByteArray exponent(blob.constData() + 16, 4);
    std::reverse(exponent.begin(), exponent.end());
    while (exponent.size() > 1 && exponent.at(0) == '\0') {
        exponent.remove(0, 1);
    }
    *exponentBig = exponent;
    return true;
}

QByteArray buildSubjectPublicKeyInfo(const QByteArray &publicBlob, QString *error)
{
    QByteArray modulus;
    QByteArray exponent;
    if (!parsePublicBlob(publicBlob, &modulus, &exponent)) {
        if (error) {
            *error = QStringLiteral("解析 RSA 公钥失败");
        }
        return {};
    }
    const QByteArray rsaPublic = derSequence({derUnsignedInteger(modulus), derUnsignedInteger(exponent)});
    return derSequence({
        derSequence({derOid(kRsaEncryptionOid), derNull()}),
        derBitString(rsaPublic),
    });
}

QByteArray privateBlobToPkcs8(const QByteArray &privateBlob, QString *error)
{
    if (privateBlob.size() < 20) {
        if (error) {
            *error = QStringLiteral("私钥数据无效");
        }
        return {};
    }
    const auto *bytes = reinterpret_cast<const unsigned char *>(privateBlob.constData());
    const quint32 bitLength = quint32(bytes[12]) | (quint32(bytes[13]) << 8)
                              | (quint32(bytes[14]) << 16) | (quint32(bytes[15]) << 24);
    const int modulusLength = int(bitLength / 8);
    const int primeLength = modulusLength / 2;
    if (modulusLength <= 0 || privateBlob.size() < 20 + modulusLength + 5 * primeLength + modulusLength) {
        if (error) {
            *error = QStringLiteral("私钥长度无效");
        }
        return {};
    }
    int offset = 20;
    const QByteArray modulus = privateBlob.mid(offset, modulusLength);
    offset += modulusLength;
    const QByteArray prime1 = privateBlob.mid(offset, primeLength);
    offset += primeLength;
    const QByteArray prime2 = privateBlob.mid(offset, primeLength);
    offset += primeLength;
    const QByteArray exponent1 = privateBlob.mid(offset, primeLength);
    offset += primeLength;
    const QByteArray exponent2 = privateBlob.mid(offset, primeLength);
    offset += primeLength;
    const QByteArray coefficient = privateBlob.mid(offset, primeLength);
    offset += primeLength;
    const QByteArray privateExponent = privateBlob.mid(offset, modulusLength);

    QByteArray publicExponent(privateBlob.constData() + 16, 4);
    std::reverse(publicExponent.begin(), publicExponent.end());
    while (publicExponent.size() > 1 && publicExponent.at(0) == '\0') {
        publicExponent.remove(0, 1);
    }

    const QByteArray pkcs1 = derSequence({
        derPositiveInteger(0),
        littleFieldToInteger(modulus),
        derUnsignedInteger(publicExponent),
        littleFieldToInteger(privateExponent),
        littleFieldToInteger(prime1),
        littleFieldToInteger(prime2),
        littleFieldToInteger(exponent1),
        littleFieldToInteger(exponent2),
        littleFieldToInteger(coefficient),
    });
    return derSequence({
        derPositiveInteger(0),
        derSequence({derOid(kRsaEncryptionOid), derNull()}),
        derOctetString(pkcs1),
    });
}

QByteArray buildCertificate(const QByteArray &subjectName,
                            const QByteArray &issuerName,
                            const QByteArray &subjectSpki,
                            const QByteArray &issuerSki,
                            const CryptoKey &issuerKey,
                            bool isCa,
                            const QList<QByteArray> &extraExtensions,
                            QString *error)
{
    const QDateTime now = QDateTime::currentDateTimeUtc();
    QByteArray serial(16, Qt::Uninitialized);
    for (int i = 0; i < 16; i += 8) {
        const quint64 value = QRandomGenerator::system()->generate64();
        for (int j = 0; j < 8; ++j) {
            serial[i + j] = static_cast<char>((value >> (56 - j * 8)) & 0xFF);
        }
    }
    serial[0] = static_cast<char>((static_cast<quint8>(serial.at(0)) & 0x7F) | 0x01);

    QByteArray body;
    body += der(0xA0, derPositiveInteger(2));
    body += derUnsignedInteger(serial);
    body += algorithmIdentifier();
    body += issuerName;
    body += derSequence({derTime(now.addDays(-1)), derTime(now.addDays(isCa ? 3650 : 825))});
    body += subjectName;
    body += subjectSpki;

    const QByteArray ski = QCryptographicHash::hash(subjectSpki, QCryptographicHash::Sha1);
    QList<QByteArray> extensions;
    extensions.append(extension(kBasicConstraintsOid, true,
                                isCa ? derSequence({derBoolean(true)}) : derSequence(QList<QByteArray>())));
    if (isCa) {
        extensions.append(extension(kKeyUsageOid, true, derBitString(QByteArray::fromHex("86"), 1)));
    } else {
        extensions.append(extension(kKeyUsageOid, true, derBitString(QByteArray::fromHex("A0"), 5)));
        extensions.append(extension(kExtKeyUsageOid, false, derSequence({derOid(kServerAuthOid)})));
    }
    for (const QByteArray &extra : extraExtensions) {
        extensions.append(extra);
    }
    extensions.append(extension(kSubjectKeyIdOid, false, derOctetString(ski)));
    if (!isCa && !issuerSki.isEmpty()) {
        extensions.append(extension(kAuthorityKeyIdOid, false,
                                    derSequence({der(0x80, issuerSki)})));
    }
    body += der(0xA3, derSequence(extensions));

    const QByteArray tbs = derSequence({body});
    const QByteArray signature = issuerKey.signSha256(tbs, error);
    if (signature.isEmpty()) {
        return {};
    }
    return derSequence({tbs, algorithmIdentifier(), derBitString(signature)});
}
#endif

QByteArray base64DecodePem(const QByteArray &pem)
{
    const QList<QByteArray> lines = pem.split('\n');
    QByteArray base64;
    bool inside = false;
    for (const QByteArray &rawLine : lines) {
        const QByteArray line = rawLine.trimmed();
        if (line.startsWith("-----BEGIN")) {
            inside = true;
            continue;
        }
        if (line.startsWith("-----END")) {
            break;
        }
        if (inside) {
            base64 += line;
        }
    }
    return QByteArray::fromBase64(base64);
}

} // namespace

CertificateStore::CertificateStore(QString directory)
    : m_directory(std::move(directory))
{
}

CertificateStore::Paths CertificateStore::paths() const
{
    return {
        m_directory + QStringLiteral("/ca.crt"),
        m_directory + QStringLiteral("/ca.key"),
        m_directory + QStringLiteral("/server.crt"),
        m_directory + QStringLiteral("/server.key"),
        m_directory + QStringLiteral("/server.fullchain.crt"),
        m_directory + QStringLiteral("/ca.native"),
    };
}

bool CertificateStore::loadCa(QByteArray *certDer, QByteArray *nativeKey, QByteArray *ski, QString *error) const
{
    const Paths p = paths();
    QFile certFile(p.caCert);
    QFile keyFile(p.caKey);
    QFile nativeFile(p.caNative);
    if (!certFile.open(QIODevice::ReadOnly) || !keyFile.open(QIODevice::ReadOnly) || !nativeFile.open(QIODevice::ReadOnly)) {
        if (error) {
            *error = QStringLiteral("CA 证书文件不存在");
        }
        return false;
    }
    const QSslCertificate cert(certFile.readAll(), QSsl::Pem);
    const QSslKey key(keyFile.readAll(), QSsl::Rsa, QSsl::Pem, QSsl::PrivateKey);
    if (cert.isNull() || key.isNull()) {
        if (error) {
            *error = QStringLiteral("无法解析 CA 证书或私钥");
        }
        return false;
    }
    *certDer = cert.toDer();
    *nativeKey = nativeFile.readAll();
    *ski = QCryptographicHash::hash(*certDer, QCryptographicHash::Sha1);
    return true;
}

bool CertificateStore::isLeafUsable() const
{
    const Paths p = paths();
    if (!QFileInfo::exists(p.serverCert) || !QFileInfo::exists(p.serverKey)
        || !QFileInfo::exists(p.serverChain)) {
        return false;
    }
    const QSslCertificate cert = QSslCertificate::fromPath(p.serverCert).value(0);
    if (cert.isNull() || cert.expiryDate() < QDateTime::currentDateTimeUtc().addDays(7)) {
        return false;
    }
    QFile file(p.serverKey);
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QSslKey key(file.readAll(), QSsl::Rsa, QSsl::Pem, QSsl::PrivateKey);
    return !key.isNull();
}

bool CertificateStore::ensure(QString *error)
{
    QDir().mkpath(m_directory);
    QByteArray caCertDer;
    QByteArray caNative;
    QByteArray caSki;
    QString caError;
    if (!loadCa(&caCertDer, &caNative, &caSki, &caError)) {
        if (!createCa(error)) {
            return false;
        }
        if (!loadCa(&caCertDer, &caNative, &caSki, &caError)) {
            if (error) {
                *error = caError;
            }
            return false;
        }
    } else {
        const QSslCertificate ca(caCertDer, QSsl::Der);
        if (ca.isNull() || ca.expiryDate() < QDateTime::currentDateTimeUtc().addDays(30)) {
            if (!createCa(error)) {
                return false;
            }
            if (!loadCa(&caCertDer, &caNative, &caSki, &caError)) {
                if (error) {
                    *error = caError;
                }
                return false;
            }
        }
    }
    if (!isLeafUsable()) {
        if (!createServerCert(caCertDer, caNative, caSki, error)) {
            return false;
        }
    }
    return true;
}

bool CertificateStore::createCa(QString *error)
{
#ifdef Q_OS_WIN
    CryptoKey key;
    if (!key.generate(error)) {
        return false;
    }
    const QByteArray publicBlob = key.exportBlob(PUBLICKEYBLOB, error);
    if (publicBlob.isEmpty()) {
        return false;
    }
    const QByteArray spki = buildSubjectPublicKeyInfo(publicBlob, error);
    if (spki.isEmpty()) {
        return false;
    }
    const QByteArray subject = nameDer(QStringLiteral("Steam CDN Redirector Local CA"),
                                       QStringLiteral("Steam CDN Redirector"));
    const QByteArray certDer = buildCertificate(subject, subject, spki, {}, key, true, {}, error);
    if (certDer.isEmpty()) {
        return false;
    }
    const QByteArray privateBlob = key.exportBlob(PRIVATEKEYBLOB, error);
    if (privateBlob.isEmpty()) {
        return false;
    }
    const QByteArray pkcs8 = privateBlobToPkcs8(privateBlob, error);
    if (pkcs8.isEmpty()) {
        return false;
    }
    const Paths p = paths();
    if (!writeFile(p.caCert, pemEncode("CERTIFICATE", certDer), error)
        || !writeFile(p.caKey, pemEncode("PRIVATE KEY", pkcs8), error)
        || !writeFile(p.caNative, privateBlob, error)) {
        return false;
    }
    Logger::instance().info(QStringLiteral("已生成本地 CA 证书"));
    return true;
#else
    Q_UNUSED(error);
    return false;
#endif
}

bool CertificateStore::createServerCert(const QByteArray &caCertDer, const QByteArray &caNativeKey,
                                        const QByteArray &caSki, QString *error)
{
#ifdef Q_OS_WIN
    CryptoKey caKey;
    if (!caKey.importNative(caNativeKey, error)) {
        return false;
    }
    CryptoKey leafKey;
    if (!leafKey.generate(error)) {
        return false;
    }
    const QByteArray publicBlob = leafKey.exportBlob(PUBLICKEYBLOB, error);
    if (publicBlob.isEmpty()) {
        return false;
    }
    const QByteArray spki = buildSubjectPublicKeyInfo(publicBlob, error);
    if (spki.isEmpty()) {
        return false;
    }

    const QStringList domains = {
        QStringLiteral("*.steamcontent.com"), QStringLiteral("*.steamchina.com"),
        QStringLiteral("*.steampowered.com.8686c.com"), QStringLiteral("*.steam.clngaa.com"),
        QStringLiteral("*.steamcontent.tnkjmec.com"), QStringLiteral("*.pphimalayanrt.com"),
        QStringLiteral("*.steam-dns.top.comcast.net"), QStringLiteral("steam.eca.qtlglb.com"),
        QStringLiteral("steam.naeu.qtlglb.com"), QStringLiteral("steam.ru.qtlglb.com"),
        QStringLiteral("*.akamaized.net"), QStringLiteral("*.ssl.hwcdn.net"),
        QStringLiteral("steam.cdn.on.net"), QStringLiteral("steam.cdn.orcon.net.nz"),
        QStringLiteral("steam.cdn.slingshot.co.nz"), QStringLiteral("steam.cdn.webra.ru"),
        QStringLiteral("*.bscstorage.net"), QStringLiteral("*.eccdnx.com"),
    };
    QList<QByteArray> sanEntries;
    for (const QString &domain : domains) {
        sanEntries.append(der(0x82, domain.toLatin1()));
    }
    const QByteArray sanExtension = extension(kSubjectAltNameOid, false, derSequence(sanEntries));

    const QByteArray issuer = nameDer(QStringLiteral("Steam CDN Redirector Local CA"),
                                      QStringLiteral("Steam CDN Redirector"));
    const QByteArray subject = nameDer(QStringLiteral("steam-cdn-redir"),
                                       QStringLiteral("Steam CDN Redirector"));
    const QByteArray certDer = buildCertificate(subject, issuer, spki, caSki, caKey, false,
                                                {sanExtension}, error);
    if (certDer.isEmpty()) {
        return false;
    }
    const QByteArray privateBlob = leafKey.exportBlob(PRIVATEKEYBLOB, error);
    const QByteArray pkcs8 = privateBlobToPkcs8(privateBlob, error);
    if (pkcs8.isEmpty()) {
        return false;
    }
    const Paths p = paths();
    if (!writeFile(p.serverCert, pemEncode("CERTIFICATE", certDer), error)
        || !writeFile(p.serverKey, pemEncode("PRIVATE KEY", pkcs8), error)
        || !writeFile(p.serverChain, pemEncode("CERTIFICATE", certDer) + pemEncode("CERTIFICATE", caCertDer), error)) {
        return false;
    }
    Logger::instance().info(QStringLiteral("已生成服务器 TLS 证书"));
    return true;
#else
    Q_UNUSED(caCertDer);
    Q_UNUSED(caNativeKey);
    Q_UNUSED(caSki);
    Q_UNUSED(error);
    return false;
#endif
}

bool CertificateStore::caInstalled(QString *error) const
{
#ifdef Q_OS_WIN
    const Paths p = paths();
    QFile file(p.caCert);
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QSslCertificate cert(file.readAll(), QSsl::Pem);
    if (cert.isNull()) {
        return false;
    }
    const QByteArray der = cert.toDer();
    const QByteArray thumbprint = QCryptographicHash::hash(der, QCryptographicHash::Sha1);
    HCERTSTORE store = CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0,
                                     CERT_SYSTEM_STORE_LOCAL_MACHINE | CERT_STORE_READONLY_FLAG,
                                     L"Root");
    if (!store) {
        if (error) {
            *error = QStringLiteral("无法打开本机受信任根证书存储");
        }
        return false;
    }
    CRYPT_HASH_BLOB hashBlob = {};
    hashBlob.cbData = static_cast<DWORD>(thumbprint.size());
    hashBlob.pbData = reinterpret_cast<BYTE *>(const_cast<char *>(thumbprint.constData()));
    PCCERT_CONTEXT found = CertFindCertificateInStore(store, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING,
                                                       0, CERT_FIND_SHA1_HASH, &hashBlob, nullptr);
    const bool installed = found != nullptr;
    if (found) {
        CertFreeCertificateContext(found);
    }
    CertCloseStore(store, 0);
    return installed;
#else
    Q_UNUSED(error);
    return false;
#endif
}

bool CertificateStore::installCa(QString *error) const
{
#ifdef Q_OS_WIN
    const Paths p = paths();
    QFile file(p.caCert);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) {
            *error = QStringLiteral("CA 证书不存在");
        }
        return false;
    }
    const QSslCertificate cert(file.readAll(), QSsl::Pem);
    if (cert.isNull()) {
        if (error) {
            *error = QStringLiteral("CA 证书无效");
        }
        return false;
    }
    const QByteArray der = cert.toDer();
    HCERTSTORE store = CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0,
                                     CERT_SYSTEM_STORE_LOCAL_MACHINE, L"Root");
    if (!store) {
        if (error) {
            *error = QStringLiteral("无法打开本机受信任根证书存储（需要管理员权限）");
        }
        return false;
    }
    const BOOL added = CertAddEncodedCertificateToStore(
        store, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING,
        reinterpret_cast<const BYTE *>(der.constData()), static_cast<DWORD>(der.size()),
        CERT_STORE_ADD_REPLACE_EXISTING, nullptr);
    CertCloseStore(store, 0);
    if (!added) {
        if (error) {
            *error = QStringLiteral("安装 CA 证书失败（错误码 %1）").arg(GetLastError());
        }
        return false;
    }
    Logger::instance().info(QStringLiteral("CA 证书已安装到受信任的根证书颁发机构"));
    return true;
#else
    Q_UNUSED(error);
    return false;
#endif
}

QSslConfiguration CertificateStore::sslConfiguration(QString *error) const
{
    const Paths p = paths();
    QFile certFile(p.serverChain);
    QFile keyFile(p.serverKey);
    if (!certFile.open(QIODevice::ReadOnly) || !keyFile.open(QIODevice::ReadOnly)) {
        if (error) {
            *error = QStringLiteral("TLS 证书或私钥不存在");
        }
        return {};
    }
    const QList<QSslCertificate> chain = QSslCertificate::fromData(certFile.readAll(), QSsl::Pem);
    const QSslKey key(keyFile.readAll(), QSsl::Rsa, QSsl::Pem, QSsl::PrivateKey);
    if (chain.isEmpty() || key.isNull()) {
        if (error) {
            *error = QStringLiteral("无法加载 TLS 证书链或私钥");
        }
        return {};
    }
    QSslConfiguration config = QSslConfiguration::defaultConfiguration();
    config.setLocalCertificateChain(chain);
    config.setPrivateKey(key);
    config.setPeerVerifyMode(QSslSocket::VerifyNone);
    config.setProtocol(QSsl::TlsV1_2OrLater);
    return config;
}
