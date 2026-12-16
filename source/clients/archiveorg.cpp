#include <lexbor/html/parser.h>
#include <lexbor/dom/interfaces/element.h>
#include <lexbor/dom/interfaces/node.h>
#include <ctime>
#include <cstdlib>
#include <fstream>
#include <map>
#include <set>
#include "pugixml.hpp"
#include "common.h"
#include "config.h"
#include "clients/remote_client.h"
#include "clients/archiveorg.h"
#include "lang.h"
#include "util.h"
#include "windows.h"

static std::map<std::string, int> month_map = {{"Jan", 1}, {"Feb", 2}, {"Mar", 3}, {"Apr", 4}, {"May", 5}, {"Jun", 6}, {"Jul", 7}, {"Aug", 8}, {"Sep", 9}, {"Oct", 10}, {"Nov", 11}, {"Dec", 12}};

static std::string ExtractRepoName(const std::string &url)
{
    std::string clean = url;
    clean = Util::Trim(clean, " ");
    size_t query = clean.find_first_of("?#");
    if (query != std::string::npos)
        clean = clean.substr(0, query);
    while (!clean.empty() && clean.back() == '/')
        clean.pop_back();

    size_t download = clean.find("/download/");
    if (download != std::string::npos)
    {
        size_t start = download + strlen("/download/");
        size_t end = clean.find('/', start);
        std::string repo = clean.substr(start, end == std::string::npos ? std::string::npos : end - start);
        return BaseClient::UnEscape(repo);
    }

    size_t slash = clean.find_last_of('/');
    if (slash != std::string::npos && slash + 1 < clean.size())
    {
        std::string repo = clean.substr(slash + 1);
        const std::string suffix = "_files.xml";
        if (repo.size() > suffix.size() && repo.compare(repo.size() - suffix.size(), suffix.size(), suffix) == 0)
            repo.resize(repo.size() - suffix.size());
        return BaseClient::UnEscape(repo);
    }
    return std::string();
}

std::string ArchiveOrgClient::GenerateRandomId(const int len)
{
    static const char alphanum[] = "0123456789abcdef";
    std::string tmp_s;
    tmp_s.reserve(len);

    for (int i = 0; i < len; ++i) {
        tmp_s += alphanum[rand() % (sizeof(alphanum) - 1)];
    }
    
    return tmp_s;
}

int ArchiveOrgClient::Connect(const std::string &url, const std::string &username, const std::string &password)
{
    this->repo_name = ExtractRepoName(url);
    this->host_url = url;
    size_t scheme_pos = url.find("://");
    size_t root_pos = url.find("/", scheme_pos + 3);
    if (root_pos != std::string::npos)
    {
        this->host_url = url.substr(0, root_pos);
        this->base_path = url.substr(root_pos);
    }
    client = new CHTTPClient([](const std::string& log){});
    client->InitSession(true, CHTTPClient::SettingsFlag::NO_FLAGS);
    client->SetCertificateFile(CACERT_FILE);
    client->SetStallTimeout(45);

    client->SetCookie("donation-identifier", GenerateRandomId(32));
    client->SetCookie("test-cookie", "1");
    client->SetCookie("abtest-identifier", GenerateRandomId(32));

    if (username.length() > 0)
        return Login(username, password);
    else if (Ping())
        this->connected = true;
    return 1;
}

int ArchiveOrgClient::Login(const std::string &username, const std::string &password)
{
    CHTTPClient::HeadersMap headers;
    CHTTPClient::HttpResponse res;

    std::string encoded_path = this->host_url + CHTTPClient::EncodeUrl("/account/login");
    CHTTPClient::PostFormInfo formdata;
    formdata.AddFormContent("username", username);
    formdata.AddFormContent("password", password);
    formdata.AddFormContent("remember", "true");
    formdata.AddFormContent("referer", "https://archive.org/");
    formdata.AddFormContent("login", "true");
    formdata.AddFormContent("submit_by_js", "true");

    if (client->UploadForm(encoded_path, headers, formdata, res))
    {
        if (res.cookies.size() > 0)
        {
            for (CHTTPClient::HeadersMap::iterator it = res.cookies.begin(); it != res.cookies.end();)
            {
                this->client->SetCookie(it->first, it->second);
                ++it;
            }
        }
        this->connected = true;
        return 1;
    }

    return 0;
}

std::vector<DirEntry> ArchiveOrgClient::ListDir(const std::string &path)
{
    CHTTPClient::HeadersMap headers;
    CHTTPClient::HttpResponse res;

    std::vector<DirEntry> out;
    DirEntry entry;
    Util::SetupPreviousFolder(path, &entry);
    out.push_back(entry);

    std::string base = this->base_path;
    base = Util::Trim(base, "/");
    std::string repo_root = "download/" + this->repo_name;
    if (!this->repo_name.empty() &&
        (base == repo_root || base.compare(0, repo_root.size() + 1, repo_root + "/") == 0))
    {
        if (this->ListDirXml(path, out))
            return out;
    }

    std::string encoded_path = this->host_url + CHTTPClient::EncodeUrl(GetFullPath(path)+"/");
    if (client->Get(encoded_path, headers, res))
    {
        lxb_status_t status;
        lxb_dom_attr_t *attr;
        lxb_dom_element_t *tr_element, *td_element;
        lxb_html_document_t *document;
        lxb_dom_collection_t *tr_collection;
        lxb_dom_collection_t *td_collection;
        std::string tmp_string;
        const lxb_char_t *value;
        size_t value_len;
        std::string lower_filter = Util::ToLower(remote_filter);

        // Extract first 100 tr in the <table id="list"> element
        std::string res_body = std::string(res.strBody.data());
        res.strBody.clear();
        size_t start_parse_pos = res_body.find("<table class=\"directory-listing-table\">");
        size_t table_list_end_pos = res_body.find("</table>", start_parse_pos);

        int rows = Util::CountOccurrence(res_body, "<tr >", start_parse_pos, table_list_end_pos);
        if (apply_native_filter_state == 2 && rows > 500)
        {
            selected_action = ACTION_APPLY_REMOTE_NATIVE_FILTER;
            return out;
        }

        start_parse_pos = Util::NthOccurrence(res_body, "<tr >", 1, start_parse_pos, table_list_end_pos);
        size_t tr_nth_start_pos = Util::NthOccurrence(res_body, "<tr >", 100, start_parse_pos, table_list_end_pos);
        size_t tr_nth_end_pos = res_body.find("</tr>", tr_nth_start_pos) + 5;;

        while (tr_nth_start_pos != std::string::npos)
        {
            std::string temp_str = "<html><body><table><tbody>" + res_body.substr(start_parse_pos, tr_nth_end_pos-start_parse_pos) + "</tbody></table></body></html>";

            document = lxb_html_document_create();
            status = lxb_html_document_parse(document, (lxb_char_t *)temp_str.c_str(), temp_str.length());
            if (status != LXB_STATUS_OK)
            {
                lxb_html_document_destroy(document);
                goto finish;
            }

            tr_collection = lxb_dom_collection_make(&document->dom_document, 128);
            if (tr_collection == NULL)
            {
                lxb_html_document_destroy(document);
                goto finish;
            }

            status = lxb_dom_elements_by_tag_name(lxb_dom_interface_element(document->body),
                                                tr_collection, (const lxb_char_t *)"tr", 2);
            if (status != LXB_STATUS_OK && lxb_dom_collection_length(tr_collection) < 2)
            {
                lxb_dom_collection_destroy(tr_collection, true);
                lxb_html_document_destroy(document);
                goto finish;
            }

            // skip row 0 , since it has the previous folder header
            for (size_t i = 0; i < lxb_dom_collection_length(tr_collection); i++)
            {
                DirEntry entry;
                std::string title, aclass;
                memset(&entry.modified, 0, sizeof(DateTime));

                tr_element = lxb_dom_collection_element(tr_collection, i);

                td_collection = lxb_dom_collection_make(&document->dom_document, 5);
                status = lxb_dom_elements_by_tag_name(tr_element,
                                                    td_collection, (const lxb_char_t *)"td", 2);
                if (status != LXB_STATUS_OK || lxb_dom_collection_length(td_collection) < 3)
                {
                    lxb_dom_collection_destroy(td_collection, true);
                    lxb_dom_collection_destroy(tr_collection, true);
                    lxb_html_document_destroy(document);
                    goto finish;
                }

                // td0 contains the <a> tag
                td_element = lxb_dom_collection_element(td_collection, 0);
                lxb_dom_node_t *a_node = Util::NextChildElement(td_element);
                // there is no a_node in protected links
                if (a_node == nullptr)
                {
                    lxb_dom_collection_destroy(td_collection, true);
                    continue;
                }

                value = lxb_dom_element_local_name(lxb_dom_interface_element(a_node), &value_len);
                tmp_string = std::string((const char *)value, value_len);
                if (tmp_string.compare("a") != 0)
                {
                    lxb_dom_collection_destroy(td_collection, true);
                    lxb_dom_collection_destroy(tr_collection, true);
                    lxb_html_document_destroy(document);
                    goto finish;
                }
                value = lxb_dom_element_get_attribute(lxb_dom_interface_element(a_node), (const lxb_char_t *)"href", 4, &value_len);
                tmp_string = std::string((const char *)value, value_len);
                if (tmp_string[tmp_string.length()-1] == '/')
                    tmp_string = tmp_string.substr(0, tmp_string.length()-1);
                tmp_string = BaseClient::UnEscape(tmp_string);
                DirEntrySetString(entry.name, "%s", tmp_string.c_str());
                DirEntrySetString(entry.directory, "%s", path.c_str());
                if (path.length() > 0 && path[path.length() - 1] == '/')
                {
                    DirEntrySetString(entry.path, "%s%s", path.c_str(), entry.name.c_str());
                }
                else
                {
                    DirEntrySetString(entry.path, "%s/%s", path.c_str(), entry.name.c_str());
                }

                if (apply_native_filter_state == 1)
                {
                    std::string temp_name = Util::ToLower(entry.name);
                    if (lower_filter.length() > 0 && temp_name.find(lower_filter) == std::string::npos)
                    {
                        lxb_dom_collection_destroy(td_collection, true);
                        continue;
                    }
                }

                // next td contains the date
                td_element = lxb_dom_collection_element(td_collection, 1);
                value = lxb_dom_node_text_content(Util::NextChildTextNode(td_element), &value_len);
                tmp_string = std::string((const char *)value, value_len);
                std::vector<std::string> date_time = Util::Split(tmp_string, " ");

                if (date_time.size() > 1)
                {
                    std::vector<std::string> adate = Util::Split(date_time[0], "-");
                    if (adate.size() == 3)
                    {
                        entry.modified.day = atoi(adate[0].c_str());
                        entry.modified.month = month_map[adate[1]];
                        entry.modified.year = atoi(adate[2].c_str());
                    }

                    std::vector<std::string> atime = Util::Split(date_time[1], ":");
                    if (atime.size() == 2)
                    {
                        entry.modified.hours = atoi(atime[0].c_str());
                        entry.modified.minutes = atoi(atime[1].c_str());
                    }
                }

                // next td contains file size, if fize size is "-", then it's a directory
                td_element = lxb_dom_collection_element(td_collection, 2);
                value = lxb_dom_node_text_content(Util::NextChildTextNode(td_element), &value_len);
                tmp_string = std::string((const char *)value, value_len);

                if (tmp_string.compare("-") == 0)
                {
                    entry.isDir = true;
                    entry.selectable = true;
                    entry.file_size = 0;
                    sprintf(entry.display_size, "%s", lang_strings[STR_FOLDER]);
                }
                else
                {
                    entry.isDir = false;
                    entry.selectable = true;
                    uint64_t multiplier = 0;
                    float fsize = atof(tmp_string.substr(0, tmp_string.size()-1).c_str());
                    switch (tmp_string[tmp_string.size()-1]) {
                        case 'B':
                            multiplier = 1;
                            break;
                        case 'K':
                            multiplier = 1024;
                            break;
                        case 'M':
                            multiplier = 1048576;
                            break;
                        case 'G':
                            multiplier = 1073741824;
                            break;
                        default:
                            multiplier = 1;
                    }
                    entry.file_size = fsize * multiplier;
                    DirEntry::SetDisplaySize(&entry);
                }

                lxb_dom_collection_destroy(td_collection, true);
                out.push_back(entry);
            }

            lxb_dom_collection_destroy(tr_collection, true);
            lxb_html_document_destroy(document);
            temp_str.clear();

            start_parse_pos = tr_nth_end_pos+1;
            tr_nth_start_pos = Util::NthOccurrence(res_body, "<tr >", 100, start_parse_pos, table_list_end_pos);
            tr_nth_end_pos = res_body.find("</tr>", tr_nth_start_pos)+5;
        }
        res_body.clear();
    }
    else
    {
        sprintf(this->response, "%s", res.errMessage.c_str());
        return out;
    }

finish:
    apply_native_filter_state = 2;
    return out;
}

bool ArchiveOrgClient::ListDirXml(const std::string &path, std::vector<DirEntry> &out)
{
    std::string xml_path = "/download/" + this->repo_name + "/" + this->repo_name + "_files.xml";
    CHTTPClient::HeadersMap headers;
    CHTTPClient::HttpResponse res;

    std::string encoded_url = this->host_url + CHTTPClient::EncodeUrl(xml_path);
    if (!client->Get(encoded_url, headers, res) || !HTTP_SUCCESS(res.iCode))
        return false;

    if (res.strBody.empty())
        return false;

    pugi::xml_document document;
    if (!document.load_buffer(res.strBody.data(), res.strBody.size()))
        return false;

    pugi::xml_node files = document.child("files");
    if (!files)
        return false;

    std::string relative = path;
    relative = Util::Trim(relative, "/ ");

    std::string base = this->base_path;
    base = Util::Trim(base, "/");
    std::string repo_root = "download/" + this->repo_name;
    if (base.size() > repo_root.size() &&
        base.compare(0, repo_root.size() + 1, repo_root + "/") == 0)
    {
        std::string connected = base.substr(repo_root.size() + 1);
        relative = connected + (relative.empty() ? "" : "/" + relative);
    }

    std::set<std::string> seen_dirs;
    std::vector<DirEntry> parsed;

    for (pugi::xml_node file = files.child("file"); file; file = file.next_sibling("file"))
    {
        const char *xml_name = file.attribute("name").value();
        if (xml_name == nullptr || xml_name[0] == '\0')
            continue;

        std::string full_name = BaseClient::UnEscape(xml_name);
        std::string child = full_name;
        if (!relative.empty())
        {
            if (full_name.size() <= relative.size() ||
                full_name.compare(0, relative.size(), relative) != 0 ||
                full_name[relative.size()] != '/')
                continue;
            child = full_name.substr(relative.size() + 1);
        }
        if (child.empty())
            continue;

        size_t slash = child.find('/');
        std::string name = slash == std::string::npos ? child : child.substr(0, slash);
        bool is_dir = slash != std::string::npos;

        if (is_dir)
        {
            if (!seen_dirs.insert(name).second)
                continue;
        }

        DirEntry entry = DirEntry();
        DirEntrySetString(entry.name, "%s", name.c_str());
        DirEntrySetString(entry.directory, "%s", path.c_str());
        if (!path.empty() && path[path.length() - 1] == '/')
            DirEntrySetString(entry.path, "%s%s", path.c_str(), entry.name.c_str());
        else
            DirEntrySetString(entry.path, "%s/%s", path.c_str(), entry.name.c_str());

        memset(&entry.modified, 0, sizeof(DateTime));
        entry.file_size = 0;
        entry.isDir = is_dir;
        entry.isLink = false;
        entry.selectable = true;

        if (!is_dir)
        {
            pugi::xml_node size = file.child("size");
            pugi::xml_node mtime = file.child("mtime");
            entry.file_size = size ? strtoull(size.text().as_string(), nullptr, 10) : 0;

            if (mtime)
            {
                time_t timestamp = (time_t)strtoll(mtime.text().as_string(), nullptr, 10);
                struct tm *local = localtime(&timestamp);
                if (local != nullptr)
                {
                    entry.modified.year = local->tm_year + 1900;
                    entry.modified.month = local->tm_mon + 1;
                    entry.modified.day = local->tm_mday;
                    entry.modified.hours = local->tm_hour;
                    entry.modified.minutes = local->tm_min;
                    entry.modified.seconds = local->tm_sec;
                }
            }
            DirEntry::SetDisplaySize(&entry);
        }
        else
        {
            sprintf(entry.display_size, "%s", lang_strings[STR_FOLDER]);
        }

        parsed.push_back(entry);
    }

    out.insert(out.end(), parsed.begin(), parsed.end());
    return true;
}
