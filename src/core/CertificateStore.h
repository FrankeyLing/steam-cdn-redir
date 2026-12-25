#pragma once

#include <QDateTime>
#include <QSslConfiguration>
#include <QString>

/// Generates and stores the local root CA and TLS server certificate using
/// Windows CNG/DPAPI-free RSA key generation and strict DER encoding. The CA is
/// only installed into LocalMachine\\Root on explicit user action.
class CertificateStore
{
public:
    struct Paths
    {
        QString caCert;
        QString caKey;
        QString serverCert;
        QString serverKey;
        QString serverChain;
        QString caNative;
    };

    explicit CertificateStore(QString directory);

    Paths paths() const;

    /// Creates missing or expiring certificates. Returns false on failure.
    bool ensure(QString *error = nullptr);

    bool caInstalled(QString *error = nullptr) const;
    bool installCa(QString *error = nullptr) const;

    /// Builds the TLS configuration used by QSslServer.
    QSslConfiguration sslConfiguration(QString *error = nullptr) const;

private:
    bool createCa(QString *error);
    bool createServerCert(const QByteArray &caCertDer, const QByteArray &caNativeKey,
                          const QByteArray &caSki, QString *error);
    bool loadCa(QByteArray *certDer, QByteArray *nativeKey, QByteArray *ski, QString *error) const;
    bool isLeafUsable() const;

    QString m_directory;
};
