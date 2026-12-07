#include <LSPClient.hpp>
#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <iostream>

using RequestID = std::string;

LSPClient::LSPClient(QString path, QStringList args)
{
    clientProcess = new QProcess();
    clientProcess->setProgram(path);
    clientProcess->setArguments(args);

    connect(clientProcess, SIGNAL(errorOccurred(QProcess::ProcessError)), this,
            SLOT(onClientError(QProcess::ProcessError)));
    connect(clientProcess, SIGNAL(readyReadStandardOutput()), this, SLOT(onClientReadyReadStdout()));
    connect(clientProcess, SIGNAL(readyReadStandardError()), this, SLOT(onClientReadyReadStderr()));
    connect(clientProcess, SIGNAL(finished(int, QProcess::ExitStatus)), this,
            SLOT(onClientFinished(int, QProcess::ExitStatus)));
    connect(clientProcess, &QProcess::started, this, &LSPClient::flushWriteBuffer);
    connect(clientProcess, &QProcess::bytesWritten, this, &LSPClient::flushWriteBuffer);

    clientProcess->start();
}

// slots

void LSPClient::onClientReadyReadStdout()
{
    readBuffer.append(clientProcess->readAllStandardOutput());

    // Process all complete messages in the buffer
    while (true)
    {
        const auto headerEnd = readBuffer.indexOf("\r\n\r\n");
        if (headerEnd == -1)
            break; // No complete header yet

        int contentLength = 0;
        bool ok = false;
        for (const QByteArray &line : readBuffer.left(headerEnd).split('\n'))
        {
            const auto colon = line.indexOf(':');
            if (colon >= 0 && line.left(colon).compare("Content-Length", Qt::CaseInsensitive) == 0)
            {
                contentLength = line.mid(colon + 1).trimmed().toInt(&ok);
                break;
            }
        }

        if (!ok || contentLength < 0)
        {
            readBuffer.clear();
            break;
        }

        const auto messageStart = headerEnd + 4;
        if (contentLength > readBuffer.size() - messageStart)
            break; // Incomplete message body, wait for more data

        QByteArray payload = readBuffer.mid(messageStart, contentLength);
        readBuffer.remove(0, messageStart + contentLength);

        QJsonParseError parseError{};
        auto msg = QJsonDocument::fromJson(payload, &parseError);

        if (parseError.error != QJsonParseError::NoError || !msg.isObject())
            continue;

        const auto obj = msg.object();
        const auto id = obj.value("id");
        const auto method = obj.value("method").toString();

        if (!id.isUndefined())
        {
            if (!method.isEmpty())
            {
                const auto params = obj.value("params");
                emit requestReceived(method, params, id);
                emit onRequest(method, (params.isUndefined() ? obj.value("param") : params).toObject(), id.toObject());
            }
            else if (obj.contains("result"))
            {
                const auto result = obj.value("result");
                emit responseReceived(id, result);
                emit onResponse(id.toObject(), result.toObject());
            }
            else if (obj.contains("error"))
            {
                const auto error = obj.value("error").toObject();
                emit errorReceived(id, error);
                emit onError(id.toObject(), error);
            }
        }
        else if (!method.isEmpty())
        {
            emit onNotify(method, obj.value("params").toObject());
        }
    }
}

void LSPClient::onClientReadyReadStderr()
{
    QString content = clientProcess->readAllStandardError();
    if (!content.isEmpty())
        emit newStderr(content);
}

void LSPClient::onClientError(QProcess::ProcessError error)
{
    emit onServerError(error);
}

void LSPClient::onClientFinished(int exitCode, QProcess::ExitStatus status)
{
    emit onServerFinished(exitCode, status);
}

// Protocol methods
RequestID LSPClient::initialize(option<DocumentUri> rootUri, const QJsonObject &capabilities)
{
    if (hasInitialized)
        return "[Didn't send request because the server is already initialized]";
    hasInitialized = true;
    InitializeParams params;
    params.processId = static_cast<unsigned int>(QCoreApplication::applicationPid());
    params.rootUri = rootUri;
    json payload = params;
    if (!capabilities.isEmpty())
        payload["capabilities"] = toNlohmann(QJsonDocument(capabilities));
    return SendRequest("initialize", std::move(payload));
}
RequestID LSPClient::shutdown()
{
    return SendRequest("shutdown", json());
}
RequestID LSPClient::sync()
{
    return SendRequest("sync", json());
}
void LSPClient::exit()
{
    SendNotification("exit", json());
}
void LSPClient::initialized()
{
    SendNotification("initialized", json::object());
}
RequestID LSPClient::registerCapability()
{
    return SendRequest("client/registerCapability", json());
}
void LSPClient::didOpen(DocumentUri uri, string_ref text, string_ref languageId, int version)
{
    DidOpenTextDocumentParams params;
    params.textDocument.uri = uri;
    params.textDocument.text = text;
    params.textDocument.languageId = languageId;
    params.textDocument.version = version;
    documentVersions[uri.str()] = version;
    SendNotification("textDocument/didOpen", params);
}
void LSPClient::didClose(DocumentUri uri)
{
    DidCloseTextDocumentParams params;
    params.textDocument.uri = uri;
    documentVersions.erase(uri.str());
    SendNotification("textDocument/didClose", params);
}
void LSPClient::didChange(DocumentUri uri, std::vector<TextDocumentContentChangeEvent> &changes,
                          option<bool> wantDiagnostics, option<int> version)
{
    DidChangeTextDocumentParams params;
    params.textDocument.uri = uri;
    auto &lastVersion = documentVersions[uri.str()];
    lastVersion = version ? *version : lastVersion + 1;
    params.textDocument.version = lastVersion;
    params.contentChanges = std::move(changes);
    params.wantDiagnostics = wantDiagnostics;
    SendNotification("textDocument/didChange", params);
}
RequestID LSPClient::rangeFomatting(DocumentUri uri, Range range)
{
    DocumentRangeFormattingParams params;
    params.textDocument.uri = uri;
    params.range = range;
    return SendRequest("textDocument/rangeFormatting", params);
}
RequestID LSPClient::foldingRange(DocumentUri uri)
{
    FoldingRangeParams params;
    params.textDocument.uri = uri;
    return SendRequest("textDocument/foldingRange", params);
}
RequestID LSPClient::selectionRange(DocumentUri uri, std::vector<Position> &positions)
{
    SelectionRangeParams params;
    params.textDocument.uri = uri;
    params.positions = std::move(positions);
    return SendRequest("textDocument/selectionRange", params);
}
RequestID LSPClient::onTypeFormatting(DocumentUri uri, Position position, string_ref ch)
{
    DocumentOnTypeFormattingParams params;
    params.textDocument.uri = uri;
    params.position = position;
    params.ch = ch;
    return SendRequest("textDocument/onTypeFormatting", params);
}
RequestID LSPClient::formatting(DocumentUri uri)
{
    DocumentFormattingParams params;
    params.textDocument.uri = uri;
    return SendRequest("textDocument/formatting", params);
}
RequestID LSPClient::codeAction(DocumentUri uri, Range range, CodeActionContext context)
{
    CodeActionParams params;
    params.textDocument.uri = uri;
    params.range = range;
    params.context = std::move(context);
    return SendRequest("textDocument/codeAction", std::move(params));
}
RequestID LSPClient::completion(DocumentUri uri, Position position, option<CompletionContext> context)
{
    CompletionParams params;
    params.textDocument.uri = uri;
    params.position = position;
    params.context = context;
    return SendRequest("textDocument/completion", params);
}
RequestID LSPClient::signatureHelp(DocumentUri uri, Position position)
{
    TextDocumentPositionParams params;
    params.textDocument.uri = uri;
    params.position = position;
    return SendRequest("textDocument/signatureHelp", params);
}
RequestID LSPClient::gotoDefinition(DocumentUri uri, Position position)
{
    TextDocumentPositionParams params;
    params.textDocument.uri = uri;
    params.position = position;
    return SendRequest("textDocument/definition", params);
}
RequestID LSPClient::gotoDeclaration(DocumentUri uri, Position position)
{
    TextDocumentPositionParams params;
    params.textDocument.uri = uri;
    params.position = position;
    return SendRequest("textDocument/declaration", params);
}
RequestID LSPClient::references(DocumentUri uri, Position position)
{
    ReferenceParams params;
    params.textDocument.uri = uri;
    params.position = position;
    return SendRequest("textDocument/references", params);
}
RequestID LSPClient::switchSourceHeader(DocumentUri uri)
{
    TextDocumentIdentifier params;
    params.uri = uri;
    return SendRequest("textDocument/references", params);
}
RequestID LSPClient::rename(DocumentUri uri, Position position, string_ref newName)
{
    RenameParams params;
    params.textDocument.uri = uri;
    params.position = position;
    params.newName = newName;
    return SendRequest("textDocument/rename", std::move(params));
}
RequestID LSPClient::hover(DocumentUri uri, Position position)
{
    TextDocumentPositionParams params;
    params.textDocument.uri = uri;
    params.position = position;
    return SendRequest("textDocument/hover", params);
}
RequestID LSPClient::documentSymbol(DocumentUri uri)
{
    DocumentSymbolParams params;
    params.textDocument.uri = uri;
    return SendRequest("textDocument/documentSymbol", params);
}
RequestID LSPClient::documentColor(DocumentUri uri)
{
    DocumentSymbolParams params;
    params.textDocument.uri = uri;
    return SendRequest("textDocument/documentColor", params);
}
RequestID LSPClient::documentHighlight(DocumentUri uri, Position position)
{
    TextDocumentPositionParams params;
    params.textDocument.uri = uri;
    params.position = position;
    return SendRequest("textDocument/documentHighlight", params);
}
RequestID LSPClient::symbolInfo(DocumentUri uri, Position position)
{
    TextDocumentPositionParams params;
    params.textDocument.uri = uri;
    params.position = position;
    return SendRequest("textDocument/symbolInfo", params);
}
RequestID LSPClient::typeHierarchy(DocumentUri uri, Position position, TypeHierarchyDirection direction, int resolve)
{
    TypeHierarchyParams params;
    params.textDocument.uri = uri;
    params.position = position;
    params.direction = direction;
    params.resolve = resolve;
    return SendRequest("textDocument/typeHierarchy", params);
}
RequestID LSPClient::workspaceSymbol(string_ref query)
{
    WorkspaceSymbolParams params;
    params.query = query;
    return SendRequest("workspace/symbol", params);
}
RequestID LSPClient::executeCommand(string_ref cmd, option<TweakArgs> tweakArgs, option<WorkspaceEdit> workspaceEdit)
{
    ExecuteCommandParams params;
    params.tweakArgs = std::move(tweakArgs);
    params.workspaceEdit = std::move(workspaceEdit);
    params.command = cmd;
    return SendRequest("workspace/executeCommand", std::move(params));
}
RequestID LSPClient::didChangeWatchedFiles(std::vector<FileEvent> &changes)
{
    DidChangeWatchedFilesParams params;
    params.changes = std::move(changes);
    return SendRequest("workspace/didChangeWatchedFiles", std::move(params));
}
RequestID LSPClient::didChangeConfiguration(ConfigurationSettings &settings)
{
    DidChangeConfigurationParams params;
    params.settings = std::move(settings);
    return SendRequest("workspace/didChangeConfiguration", std::move(params));
}

// general send and notify
void LSPClient::sendNotification(string_ref method, QJsonDocument &jsonDoc)
{
    json doc = toNlohmann(jsonDoc);
    notify(method, doc);
}

RequestID LSPClient::sendRequest(string_ref method, QJsonDocument &jsonDoc)
{
    return SendRequest(method, toNlohmann(jsonDoc));
}

void LSPClient::sendResponse(const QJsonValue &id, const QJsonValue &result)
{
    const QJsonObject response{{"jsonrpc", "2.0"}, {"id", id}, {"result", result}};
    writeToServer(QJsonDocument(response).toJson(QJsonDocument::Compact));
}

void LSPClient::sendErrorResponse(const QJsonValue &id, int code, const QString &message)
{
    const QJsonObject error{{"code", code}, {"message", message}};
    const QJsonObject response{{"jsonrpc", "2.0"}, {"id", id}, {"error", error}};
    writeToServer(QJsonDocument(response).toJson(QJsonDocument::Compact));
}

// general send and notify
void LSPClient::SendNotification(string_ref method, json jsonDoc)
{
    notify(method, std::move(jsonDoc));
}

RequestID LSPClient::SendRequest(string_ref method, json jsonDoc)
{
    const std::string id = std::to_string(++lastRequestID);
    request(method, std::move(jsonDoc), id);
    return id;
}

// private

void LSPClient::writeToServer(const QByteArray &content)
{
    if (clientProcess->state() == QProcess::NotRunning)
        return;

    writeBuffer.append("Content-Length: ");
    writeBuffer.append(QByteArray::number(content.size()));
    writeBuffer.append("\r\n\r\n");
    writeBuffer.append(content);
    flushWriteBuffer();
}

void LSPClient::flushWriteBuffer()
{
    if (clientProcess->state() != QProcess::Running || writeBuffer.isEmpty())
        return;

    const auto written = clientProcess->write(writeBuffer);
    if (written > 0)
        writeBuffer.remove(0, written);
}

json LSPClient::toNlohmann(const QJsonDocument &doc)
{
    return doc.isNull() ? json() : json::parse(doc.toJson(QJsonDocument::Compact).toStdString());
}

void LSPClient::notify(string_ref method, json value)
{
    json payload = {{"jsonrpc", "2.0"}, {"method", method}};
    if (!value.is_null())
        payload["params"] = std::move(value);
    writeToServer(QByteArray::fromStdString(payload.dump()));
}

void LSPClient::request(string_ref method, json param, RequestID id)
{
    json rpc = {{"jsonrpc", "2.0"}, {"id", id}, {"method", method}};
    if (!param.is_null())
        rpc["params"] = std::move(param);
    writeToServer(QByteArray::fromStdString(rpc.dump()));
}

LSPClient::~LSPClient()
{
    {
        if (clientProcess != nullptr)
        {
            clientProcess->kill();
            delete clientProcess;
        }
    }
}
