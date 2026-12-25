#include "core/TargetCatalog.h"

#include <QSet>

namespace
{
const QVector<CdnTarget> &catalog()
{
    static const QVector<CdnTarget> targets = {
        {QStringLiteral("baishan"), QStringLiteral("白山云"), QStringLiteral("st.dl.bscstorage.net"),
         QStringLiteral("国内 CDN · 免 token"), 100.0, false, true},
        {QStringLiteral("clngaa"), QStringLiteral("金山云 / 新流云"), QStringLiteral("dl.steam.clngaa.com"),
         QStringLiteral("国内 CDN · 需 Steam 登录 token"), 100.0, true, true},
        {QStringLiteral("aliyun"), QStringLiteral("阿里云"), QStringLiteral("xz.pphimalayanrt.com"),
         QStringLiteral("国内 CDN · 需 Steam 登录 token"), 100.0, true, true},
        {QStringLiteral("eccdnx"), QStringLiteral("白山云 eccdnx"), QStringLiteral("st.dl.eccdnx.com"),
         QStringLiteral("国内 CDN · 需 Steam 登录 token"), 100.0, true, true},
        {QStringLiteral("alibaba"), QStringLiteral("阿里云 SteamPipe"), QStringLiteral("alibaba.cdn.steampipe.steamcontent.com"),
         QStringLiteral("国内 CDN · 免 token（实测很慢）"), 0.5, false, true},
        {QStringLiteral("google2"), QStringLiteral("Google Cloud CDN"), QStringLiteral("google2.cdn.steampipe.steamcontent.com"),
         QStringLiteral("海外 CDN · 免 token"), 10.0, false, false},
        {QStringLiteral("akamai_partner"), QStringLiteral("Akamai Partner"), QStringLiteral("steampipe-partner.akamaized.net"),
         QStringLiteral("海外 CDN · 免 token"), 5.0, false, false},
        {QStringLiteral("akamai_kr"), QStringLiteral("Akamai KR"), QStringLiteral("steampipe-kr.akamaized.net"),
         QStringLiteral("海外 CDN · 免 token"), 5.0, false, false},
    };
    return targets;
}
} // namespace

const QVector<CdnTarget> &TargetCatalog::all()
{
    return catalog();
}

const CdnTarget *TargetCatalog::find(const QString &key)
{
    for (const CdnTarget &target : catalog()) {
        if (target.key == key) {
            return &target;
        }
    }
    return nullptr;
}

QVector<CdnTarget> TargetCatalog::resolve(const QStringList &keys)
{
    QVector<CdnTarget> result;
    for (const CdnTarget &target : catalog()) {
        if (keys.contains(target.key)) {
            result.append(target);
        }
    }
    return result;
}

QStringList TargetCatalog::defaultKeys()
{
    return {QStringLiteral("baishan"), QStringLiteral("clngaa"), QStringLiteral("aliyun")};
}

QStringList TargetCatalog::domesticKeys()
{
    QStringList keys;
    for (const CdnTarget &target : catalog()) {
        if (target.domestic) {
            keys.append(target.key);
        }
    }
    return keys;
}

QSet<QString> TargetCatalog::targetHosts(const QStringList &keys)
{
    QSet<QString> hosts;
    for (const CdnTarget &target : catalog()) {
        if (keys.contains(target.key)) {
            hosts.insert(target.host.toLower());
        }
    }
    return hosts;
}
