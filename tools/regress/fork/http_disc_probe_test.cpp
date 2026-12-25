// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 LibreELEC Hades Fork

#include "HttpSourceMemory.h"
#include "SpecialProtocol.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>

std::string CSpecialProtocol::TranslatePath(const std::string&)
{
  return {};
}

namespace
{
int g_checks = 0;
int g_failures = 0;

void Check(bool ok, const char* msg)
{
  ++g_checks;
  if (!ok)
  {
    ++g_failures;
    std::fprintf(stderr, "FAIL: %s\n", msg);
  }
}

std::string ReadFile(const std::string& path)
{
  std::ifstream in(path);
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}
} // namespace

int main(int argc, char** argv)
{
  using namespace XFILE;
  using namespace std::chrono_literals;

  // 1. RememberRedirect preserves target, mimeType, seekable, and Content-Disposition fileName
  CHttpSourceMemory::Clear();
  const std::string origin = "http://192.168.5.222:3000/redirect_url";
  const std::string cdnIso = "https://cdnfhnfile.115cdn.net/abc/movie.iso?t=1";
  CHttpSourceMemory::RememberRedirect(origin, cdnIso, "application/force-download", true,
                                      "Decision.to.Leave.2022.iso");
  const auto gotRedirect = CHttpSourceMemory::FindByOrigin(origin + "|User-Agent=Kodi", 30s);
  Check(gotRedirect.has_value(), "FindByOrigin matches redirect ignoring protocol options");
  if (gotRedirect)
  {
    Check(gotRedirect->target == cdnIso, "FindByOrigin returns redirected ISO URL");
    Check(gotRedirect->mimeType == "application/force-download", "FindByOrigin keeps CDN MIME type");
    Check(gotRedirect->seekable, "FindByOrigin keeps seekable flag");
    Check(gotRedirect->fileName == "Decision.to.Leave.2022.iso",
          "FindByOrigin keeps Content-Disposition fileName");
  }

  // 2. RememberDirect preserves Content-Disposition fileName for extensionless direct URLs
  const std::string directUrl = "https://cdn.example.com/stream/12345";
  CHttpSourceMemory::RememberDirect(directUrl, "application/octet-stream", "BD_DISC.ISO");
  const auto gotDirect = CHttpSourceMemory::FindByOrigin(directUrl, 30s);
  Check(gotDirect.has_value(), "FindByOrigin matches direct URL");
  if (gotDirect)
  {
    Check(gotDirect->target == directUrl, "Direct entry target equals origin");
    Check(gotDirect->fileName == "BD_DISC.ISO", "Direct entry keeps Content-Disposition fileName");
  }

  // 3. Disc-image MIME helper rejects generic download types while matching ISO/UDF types
  Check(CHttpSourceMemory::IsDiscImageMimeType("application/x-iso9660-image"),
        "recognizes application/x-iso9660-image");
  Check(!CHttpSourceMemory::IsDiscImageMimeType("application/force-download"),
        "does not treat application/force-download as explicit disc MIME");
  Check(!CHttpSourceMemory::IsDiscImageMimeType("application/octet-stream"),
        "does not treat application/octet-stream as explicit disc MIME");

  // 4. NormalizeHttpUrl converts raw spaces and UTF-8 Chinese while preserving options and syntax
  const std::string rawUrl =
      "http://192.168.50.254:30000/api/v1/plugin/P115StrmHelper/redirect_url?pickcode=123&file_name=[双子杀手].iso";
  const std::string expectedUrl =
      "http://192.168.50.254:30000/api/v1/plugin/P115StrmHelper/redirect_url?pickcode=123&file_name=[%E5%8F%8C%E5%AD%90%E6%9D%80%E6%89%8B].iso";
  Check(CHttpSourceMemory::NormalizeHttpUrl(rawUrl) == expectedUrl,
        "NormalizeHttpUrl encodes UTF-8 Chinese query without altering brackets");
  Check(CHttpSourceMemory::NormalizeHttpUrl("https://example.com/media/Movie Name.mkv") ==
            "https://example.com/media/Movie%20Name.mkv",
        "NormalizeHttpUrl encodes spaces to %20");
  Check(CHttpSourceMemory::NormalizeHttpUrl(expectedUrl) == expectedUrl,
        "NormalizeHttpUrl is idempotent on already encoded URL");
  Check(CHttpSourceMemory::NormalizeHttpUrl("http://example.com/file name.iso|User-Agent=Kodi") ==
            "http://example.com/file%20name.iso|User-Agent=Kodi",
        "NormalizeHttpUrl preserves Kodi protocol options");
  Check(CHttpSourceMemory::NormalizeHttpUrl("smb://nas/share/电影.mkv") == "smb://nas/share/电影.mkv",
        "NormalizeHttpUrl ignores non-HTTP URLs");
  Check(CHttpSourceMemory::NormalizeHttpUrl("https:/") == "https:/",
        "NormalizeHttpUrl handles truncated 7-byte https:/ safely");
  Check(CHttpSourceMemory::Key(rawUrl) == CHttpSourceMemory::Key(expectedUrl),
        "Key produces identical normalized keys for raw and encoded URLs");

  // 5. Source checks on unpacked Kodi files (when Kodi dir path is passed)
  if (argc > 1)
  {
    const std::string kodiDir = argv[1];
    const std::string appPlay = ReadFile(kodiDir + "/xbmc/application/ApplicationPlay.cpp");
    const std::string curlFile = ReadFile(kodiDir + "/xbmc/filesystem/CurlFile.cpp");
    const std::string m3u = ReadFile(kodiDir + "/xbmc/playlists/PlayListM3U.cpp");

    const size_t findPos = appPlay.find("CHttpSourceMemory::FindByOrigin(path");
    const size_t mimePos = appPlay.find("!IsGenericDownloadMimeType(mime)");
    const size_t probePos = appPlay.find("CTargetProbe probe{path");
    Check(findPos != std::string::npos, "DetectDiscImage checks CHttpSourceMemory::FindByOrigin");
    Check(mimePos != std::string::npos, "DetectDiscImage uses IsGenericDownloadMimeType");
    Check(probePos != std::string::npos, "DetectDiscImage keeps CTargetProbe fallback");
    Check(findPos < mimePos && mimePos < probePos,
          "FindByOrigin runs before MIME guard and CTargetProbe fallback");
    Check(appPlay.find("MUSIC::IsAudio(item) && !VIDEO::IsVideo(item)") != std::string::npos,
          "DetectDiscImage avoids mistaking video strm for pure audio");
    Check(appPlay.find("application/force-download") != std::string::npos &&
              appPlay.find("application/x-download") != std::string::npos,
          "IsGenericDownloadMimeType covers download MIME types");
    Check(appPlay.find("CHttpSourceMemory::NormalizeHttpUrl") != std::string::npos,
          "ApplicationPlay normalizes HTTP URLs for playback");

    Check(curlFile.find("const std::string& origin = cachedOrigin.empty() ? m_url : cachedOrigin;") !=
              std::string::npos,
          "CCurlFile::Stat compares efurl against cachedOrigin when reusing redirects");
    Check(curlFile.find("!url2.IsLocalHost()") != std::string::npos,
          "CCurlFile::Stat skips RememberDirect for localhost");
    Check(curlFile.find("CHttpSourceMemory::RememberDirect(asked, mimeType, fileName);") !=
              std::string::npos,
          "CCurlFile::ProbeTarget remembers direct responses with fileName");
    Check(curlFile.find("GetRedirectURL()") != std::string::npos,
          "CCurlFile::ProbeTarget checks hop-by-hop redirects");
    Check(curlFile.find("CHttpSourceMemory::NormalizeHttpUrl(m_url)") != std::string::npos,
          "CCurlFile::ParseAndCorrectUrl normalizes HTTP URLs");

    Check(m3u.find("CHttpSourceMemory::NormalizeHttpUrl(filePath)") != std::string::npos,
          "PlayListM3U normalizes HTTP URLs when loading");

    const std::string bluray = ReadFile(kodiDir + "/xbmc/cores/VideoPlayer/DVDInputStreams/DVDInputStreamBluray.cpp");
    Check(bluray.find("XFILE::CUDFContext::SuspendIdle();") != std::string::npos,
          "DVDInputStreamBluray::OpenStream suspends idle UDF connection");
  }

  if (g_failures > 0)
  {
    std::fprintf(stderr, "http_disc_probe_test: %d/%d checks failed\n", g_failures, g_checks);
    return EXIT_FAILURE;
  }
  std::printf("http_disc_probe_test: %d/%d checks passed\n", g_checks, g_checks);
  return EXIT_SUCCESS;
}
