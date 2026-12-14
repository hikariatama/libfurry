#include "storage.h"

#ifdef Q_OS_MACOS
#import <CommonCrypto/CommonCryptor.h>
#import <CommonCrypto/CommonKeyDerivation.h>
#import <Foundation/Foundation.h>
#import <Security/Security.h>

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>

namespace libfurry::mac_secret {

static NSString *serviceName() { return @"local.e322.mac.credentials"; }

static NSString *accountTag(const QString &profileDir) {
  const QString canon = QDir::cleanPath(QDir(profileDir).absolutePath());
  const QByteArray hash = QCryptographicHash::hash(canon.toUtf8(), QCryptographicHash::Sha256).toHex();
  return [NSString stringWithUTF8String:hash.constData()];
}

std::optional<Credentials> loadKeychain(const QString &profileDir, QString *errorOut) {
  @autoreleasepool {
    NSDictionary *query = @{
      (__bridge id)kSecClass : (__bridge id)kSecClassGenericPassword,
      (__bridge id)kSecAttrService : serviceName(),
      (__bridge id)kSecAttrAccount : accountTag(profileDir),
      (__bridge id)kSecReturnData : @YES,
      (__bridge id)kSecMatchLimit : (__bridge id)kSecMatchLimitOne,
    };
    CFTypeRef result = nullptr;
    OSStatus status = SecItemCopyMatching((__bridge CFDictionaryRef)query, &result);
    if (status == errSecItemNotFound) return std::nullopt;
    if (status != errSecSuccess || !result) {
      if (errorOut) *errorOut = QStringLiteral("Keychain read failed (%1)").arg(int(status));
      return std::nullopt;
    }
    id obj = CFBridgingRelease(result);
    if (![obj isKindOfClass:[NSData class]]) {
      if (errorOut) *errorOut = QStringLiteral("Keychain returned unexpected data type");
      return std::nullopt;
    }
    NSData *data = static_cast<NSData *>(obj);
    const QByteArray raw(static_cast<const char *>(data.bytes), qsizetype(data.length));
    const QJsonDocument doc = QJsonDocument::fromJson(raw);
    if (!doc.isObject()) {
      if (errorOut) *errorOut = QStringLiteral("Stored Keychain credentials are corrupt");
      return std::nullopt;
    }
    Credentials c;
    c.username = doc.object().value(QStringLiteral("username")).toString().trimmed();
    c.apiKey = doc.object().value(QStringLiteral("apiKey")).toString().trimmed();
    if (!c.isValid()) {
      if (errorOut) *errorOut = QStringLiteral("Stored Keychain credentials are invalid");
      return std::nullopt;
    }
    return c;
  }
}

bool saveKeychain(const QString &profileDir, const Credentials &creds, QString *errorOut) {
  @autoreleasepool {
    QJsonObject obj{{QStringLiteral("username"), creds.username}, {QStringLiteral("apiKey"), creds.apiKey}};
    const QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    NSData *data = [NSData dataWithBytes:bytes.constData() length:NSUInteger(bytes.size())];
    NSDictionary *query = @{
      (__bridge id)kSecClass : (__bridge id)kSecClassGenericPassword,
      (__bridge id)kSecAttrService : serviceName(),
      (__bridge id)kSecAttrAccount : accountTag(profileDir),
    };
    NSDictionary *update = @{(__bridge id)kSecValueData : data};
    OSStatus status = SecItemUpdate((__bridge CFDictionaryRef)query, (__bridge CFDictionaryRef)update);
    if (status == errSecItemNotFound) {
      NSMutableDictionary *add = [query mutableCopy];
      add[(__bridge id)kSecValueData] = data;
      add[(__bridge id)kSecAttrAccessible] = (__bridge id)kSecAttrAccessibleWhenUnlockedThisDeviceOnly;
      status = SecItemAdd((__bridge CFDictionaryRef)add, nullptr);
    }
    if (status != errSecSuccess) {
      if (errorOut) *errorOut = QStringLiteral("Keychain save failed (%1)").arg(int(status));
      return false;
    }
    return true;
  }
}

bool clearKeychain(const QString &profileDir, QString *errorOut) {
  @autoreleasepool {
    NSDictionary *query = @{
      (__bridge id)kSecClass : (__bridge id)kSecClassGenericPassword,
      (__bridge id)kSecAttrService : serviceName(),
      (__bridge id)kSecAttrAccount : accountTag(profileDir),
    };
    OSStatus status = SecItemDelete((__bridge CFDictionaryRef)query);
    if (status != errSecSuccess && status != errSecItemNotFound) {
      if (errorOut) *errorOut = QStringLiteral("Keychain delete failed (%1)").arg(int(status));
      return false;
    }
    return true;
  }
}

// Read-only migration of legacy Electron safeStorage credentials.bin (v10 prefix + AES-128-CBC with PBKDF2 key from Keychain).
std::optional<Credentials> migrateElectronCredentials(const QString &profileDir) {
  @autoreleasepool {
    const QString binPath = QDir(profileDir).filePath(QStringLiteral("credentials.bin"));
    QFile f(binPath);
    if (!f.exists() || !f.open(QIODevice::ReadOnly)) return std::nullopt;
    const QByteArray blob = f.read(65536);
    if (blob.size() <= 3 || !blob.startsWith("v10")) return std::nullopt;

    NSArray<NSString *> *services = @[ @"libfurry Safe Storage", @"e322 Safe Storage" ];
    for (NSString *svc in services) {
      NSDictionary *q = @{
        (__bridge id)kSecClass : (__bridge id)kSecClassGenericPassword,
        (__bridge id)kSecAttrService : svc,
        (__bridge id)kSecReturnData : @YES,
        (__bridge id)kSecMatchLimit : (__bridge id)kSecMatchLimitOne,
      };
      CFTypeRef res = nullptr;
      if (SecItemCopyMatching((__bridge CFDictionaryRef)q, &res) != errSecSuccess || !res) continue;
      id obj = CFBridgingRelease(res);
      if (![obj isKindOfClass:[NSData class]]) continue;
      NSData *pw = static_cast<NSData *>(obj);
      uint8_t key[16]{};
      static const uint8_t salt[] = "saltysalt";
      if (CCKeyDerivationPBKDF(kCCPBKDF2, static_cast<const char *>(pw.bytes), pw.length,
                               salt, 9, kCCPRFHmacAlgSHA1, 1003, key, sizeof(key)) != kCCSuccess) {
        continue;
      }
      uint8_t iv[16];
      memset(iv, ' ', sizeof(iv));
      const QByteArray cipher = blob.mid(3);
      QByteArray plain(cipher.size() + kCCBlockSizeAES128, Qt::Uninitialized);
      size_t outLen = 0;
      if (CCCrypt(kCCDecrypt, kCCAlgorithmAES128, kCCOptionPKCS7Padding,
                  key, sizeof(key), iv, cipher.constData(), size_t(cipher.size()),
                  plain.data(), size_t(plain.size()), &outLen) != kCCSuccess) {
        continue;
      }
      plain.resize(qsizetype(outLen));
      const QJsonDocument doc = QJsonDocument::fromJson(plain);
      if (!doc.isObject()) continue;
      Credentials c;
      c.username = doc.object().value(QStringLiteral("username")).toString().trimmed();
      c.apiKey = doc.object().value(QStringLiteral("apiKey")).toString().trimmed();
      if (c.isValid()) return c;
    }
    return std::nullopt;
  }
}

}  // namespace libfurry::mac_secret
#endif
