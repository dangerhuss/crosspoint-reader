#include "KOReaderCredentialStore.h"

#include <Logging.h>
#include <MD5Builder.h>
#include <ObfuscationUtils.h>
#include <base64.h>

namespace {
// Used only to preserve the protocol profile of older saved configurations.
constexpr char UPSTREAM_CROSSPOINT_SERVER_URL[] = "https://sync.crosspointreader.com";

// Bumped when a change to defaults would alter behavior for existing configs.
constexpr uint8_t CONFIG_VERSION = 3;
}  // namespace

void KOReaderCredentialStore::toJson(JsonDocument& doc) const {
  doc["cfgVersion"] = CONFIG_VERSION;
  doc["username"] = getUsername();
  doc["password_obf"] = obfuscation::obfuscateToBase64(getPassword());
  doc["serverUrl"] = getServerUrl();
  doc["serverType"] = static_cast<uint8_t>(getServerType());
  doc["matchMethod"] = static_cast<uint8_t>(getMatchMethod());
  doc["sendMetadata"] = getSendMetadata();
  doc["syncClippings"] = getSyncClippings();
  doc["syncOnSleep"] = getSyncOnSleep();
  doc["syncBehavior"] = static_cast<uint8_t>(getSyncBehavior());
  JsonArray headers = doc["headers"].to<JsonArray>();
  for (const auto& header : customHeaders) {
    JsonObject headerObj = headers.add<JsonObject>();
    headerObj["name"] = header.name;
    headerObj["value_obf"] = obfuscation::obfuscateToBase64(header.value);
  }
}

bool KOReaderCredentialStore::fromJson(JsonVariantConst doc) {
  std::string user = doc["username"] | "";

  bool needsResave = false;
  std::string pass = extractPassword(doc, needsResave);

  setCredentials(user, pass);
  setServerUrl(doc["serverUrl"] | "");

  const uint8_t cfgVersion = doc["cfgVersion"] | (uint8_t)1;
  // Pre-v2 accounts without a saved URL used the standard KOSync profile.
  const bool legacyAccountWithoutUrl = cfgVersion < 2 && getServerUrl().empty() && hasCredentials();

  const JsonVariantConst serverTypeValue = doc["serverType"];
  if (cfgVersion < CONFIG_VERSION || serverTypeValue.isNull()) {
    const bool useCrossPointProfile =
        !legacyAccountWithoutUrl && (getServerUrl().empty() || getBaseUrl() == UPSTREAM_CROSSPOINT_SERVER_URL);
    setServerType(useCrossPointProfile ? KOReaderServerType::CROSSPOINT : KOReaderServerType::KOSYNC);
    needsResave = true;
  } else {
    const uint8_t type = serverTypeValue.as<uint8_t>();
    if (type <= static_cast<uint8_t>(KOReaderServerType::OTHER)) {
      setServerType(static_cast<KOReaderServerType>(type));
    } else {
      LOG_DBG("KRS", "Invalid serverType %u in JSON, resetting to KOSYNC", type);
      setServerType(KOReaderServerType::KOSYNC);
      needsResave = true;
    }
  }

  uint8_t method = doc["matchMethod"] | (uint8_t)0;
  if (method <= static_cast<uint8_t>(DocumentMatchMethod::BINARY)) {
    setMatchMethod(static_cast<DocumentMatchMethod>(method));
  } else {
    LOG_DBG("KRS", "Invalid matchMethod %u in JSON, resetting to FILENAME", method);
    setMatchMethod(DocumentMatchMethod::FILENAME);
  }
  setSendMetadata(doc["sendMetadata"] | false);
  setSyncClippings(doc["syncClippings"] | false);
  setSyncOnSleep(doc["syncOnSleep"] | false);

  size_t headerIndex = 0;
  for (JsonObjectConst headerObj : doc["headers"].as<JsonArrayConst>()) {
    if (headerIndex >= MAX_CUSTOM_HEADERS) break;
    customHeaders[headerIndex].name = headerObj["name"] | "";
    customHeaders[headerIndex].value = obfuscation::deobfuscateFromBase64(headerObj["value_obf"] | "");
    headerIndex++;
  }

  const JsonVariantConst behaviorValue = doc["syncBehavior"];
  const bool missingBehavior = behaviorValue.isNull();
  uint8_t behavior = behaviorValue | static_cast<uint8_t>(KOReaderSyncBehavior::ASK_EVERY_TIME);
  if (behavior <= static_cast<uint8_t>(KOReaderSyncBehavior::SMART)) {
    setSyncBehavior(static_cast<KOReaderSyncBehavior>(behavior));
    needsResave = needsResave || missingBehavior;
  } else {
    LOG_DBG("KRS", "Invalid syncBehavior %u in JSON, resetting to ASK_EVERY_TIME", behavior);
    setSyncBehavior(KOReaderSyncBehavior::ASK_EVERY_TIME);
    needsResave = true;
  }

  if (needsResave) {
    LOG_DBG("KRS", "Resaving KOReader credentials to update format");
    requestResave();
  }

  return true;
}

void KOReaderCredentialStore::setCredentials(const std::string& user, const std::string& pass) {
  username = user;
  password = pass;
  LOG_DBG("KRS", "Set credentials for user: %s", user.c_str());
}

std::string KOReaderCredentialStore::getMd5Password() const {
  if (password.empty()) {
    return "";
  }

  // Calculate MD5 hash of password using ESP32's MD5Builder
  MD5Builder md5;
  md5.begin();
  md5.add(password.c_str());
  md5.calculate();

  return md5.toString().c_str();
}

std::string KOReaderCredentialStore::getBasicAuthorization() const {
  const std::string credentials = username + ":" + password;
  return std::string("Basic ") + base64::encode(credentials.c_str()).c_str();
}

bool KOReaderCredentialStore::hasCredentials() const { return !username.empty() && !password.empty(); }

void KOReaderCredentialStore::setServerUrl(const std::string& url) {
  serverUrl = url;
  LOG_DBG("KRS", "Set server URL: %s", url.empty() ? "(unset)" : url.c_str());
}

std::string KOReaderCredentialStore::getBaseUrl() const {
  if (serverUrl.empty()) return {};
  std::string url = serverUrl.find("://") == std::string::npos ? "https://" + serverUrl : serverUrl;

  // Strip trailing slashes to avoid double-slash in API paths
  while (!url.empty() && url.back() == '/') {
    url.pop_back();
  }

  return url;
}

void KOReaderCredentialStore::setServerType(KOReaderServerType type) {
  if (static_cast<uint8_t>(type) > static_cast<uint8_t>(KOReaderServerType::OTHER)) {
    type = KOReaderServerType::KOSYNC;
  }
  serverType = type;
  LOG_DBG("KRS", "Set server type: %u", static_cast<unsigned>(type));
}

void KOReaderCredentialStore::setMatchMethod(DocumentMatchMethod method) {
  matchMethod = method;
  LOG_DBG("KRS", "Set match method: %s", method == DocumentMatchMethod::FILENAME ? "Filename" : "Binary");
}

void KOReaderCredentialStore::setSendMetadata(bool enabled) {
  sendMetadata = enabled;
  LOG_DBG("KRS", "Set send metadata: %s", enabled ? "true" : "false");
}

void KOReaderCredentialStore::setSyncBehavior(KOReaderSyncBehavior behavior) {
  if (static_cast<uint8_t>(behavior) > static_cast<uint8_t>(KOReaderSyncBehavior::SMART)) {
    behavior = KOReaderSyncBehavior::ASK_EVERY_TIME;
  }
  syncBehavior = behavior;
  LOG_DBG("KRS", "Set sync behavior: %s", behavior == KOReaderSyncBehavior::SMART ? "Smart" : "Ask");
}

void KOReaderCredentialStore::setCustomHeader(size_t index, const std::string& name, const std::string& value) {
  if (index >= MAX_CUSTOM_HEADERS) return;
  customHeaders[index].name = name;
  customHeaders[index].value = value;
  LOG_DBG("KRS", "Set custom header %zu: %s", index, name.empty() ? "(cleared)" : name.c_str());
}
