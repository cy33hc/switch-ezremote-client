#ifndef SMBCLIENT_H
#define SMBCLIENT_H

#include <sys/socket.h>
#include <arpa/inet.h>
#include <time.h>
#include <string>
#include <vector>
#include <smb2/smb2.h>
#include <smb2/libsmb2.h>
#include "common.h"
#include "remote_client.h"

#define SMB_CLIENT_MAX_FILENAME_LEN 256

class SmbClient : public RemoteClient
{
public:
	SmbClient();
	~SmbClient();
	int Connect(const std::string &url, const std::string &user, const std::string &pass);
	int Mkdir(const std::string &path);
	int Rmdir(const std::string &path, bool recursive);
	int Size(const std::string &path, uint64_t *size);
	int Get(const std::string &outputfile, const std::string &path, uint64_t offset = 0);
	int GetRange(const std::string &path, void *buffer, uint64_t size, uint64_t offset);
	int GetRangeStream(const std::string &path, void *ctx, uint64_t offset, uint64_t size, RangeStreamCallback cb);
	int Put(const std::string &inputfile, const std::string &path, uint64_t offset = 0);
	int Rename(const std::string &src, const std::string &dst);
	int Delete(const std::string &path);
	bool FileExists(const std::string &path);
    int Copy(const std::string &from, const std::string &to);
    int Move(const std::string &from, const std::string &to);
	std::vector<DirEntry> ListDir(const std::string &path);
	int GetRange(void *fp, void *buffer, uint64_t size, uint64_t offset);
	void *Open(const std::string &path, int flags);
	void Close(void *fp);
	bool IsConnected();
	bool Ping();
	const char *LastResponse();
	int Quit();
	std::string GetPath(std::string ppath1, std::string ppath2);
	int Head(const std::string &path, void *buffer, uint16_t len);
	ClientType clientType();
	uint32_t SupportedActions();
	bool SupportsRange(const std::string &path);
	bool SupportsResumeUpload(const std::string &path);

private:
	int _Rmdir(const std::string &path);
	struct smb2_context *smb2 = nullptr;
	char response[1024];
	bool connected = false;
};

#endif
