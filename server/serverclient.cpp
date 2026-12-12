#include "serverclient.h"
#include "server.h"
#include <QRegularExpression>
#include <QRandomGenerator>
#include <QDebug>
#include <cstring>
#include <memory>

ServerClient::ServerClient(QObject *parent, QTcpSocket *socket, Server *server, int clientID): ServerClientInfo(parent), _socket(socket), _server(server), _id(clientID)
{
  _socket->setParent(this);
  connect(_socket, &QTcpSocket::readyRead, this, &ServerClient::request);
  connect(_socket, &QTcpSocket::disconnected, this, [this](){
    emit disconnectRequested(_id, DisconnectReason::ConnectionClosed);
  });

  //-- Клиент должен высылать подтверждение каждые N секунд, если с последнего запроса клиента о подтверждении прошло N времени, значит клиент больше недоступен
  _aliveTimeOverTimer =new QTimer(this);
  _aliveTimeOverTimer->setInterval(120000);
  _aliveTimeOverTimer->start();
  connect(_aliveTimeOverTimer, &QTimer::timeout, this, &ServerClient::aliveTimeOver);

  qDebug()<<"New client ID:"<<_id;
}

ServerClient::~ServerClient()
{
  //-- Останавливаем всех стримеров
  foreach (TServerClientStreamerThread clientStreamer, _streamers) {
    if ( clientStreamer.thread==nullptr ) { continue; }
    if ( !clientStreamer.thread->isRunning() && !clientStreamer.thread->isFinished() ) {
      delete clientStreamer.streamer; //-- После SETUP поток мог ещё не запускаться
    } else {
      clientStreamer.thread->quit();
      clientStreamer.thread->wait();
    }
  }

  qDebug()<<"";
}

int ServerClient::clientID()
{
  return _id;
}

/**
* @brief Возникли ошибки с камерой (соответственно с потоком то же)
*/
void ServerClient::onCameraErrored()
{
  //TODO: Остановить у идалить стример, перезапустить камеру, как перезапустится создать и запустить стример. Добавить таймаут, после которого клиента удалять если не получилось.
  emit disconnectRequested(_id, DisconnectReason::CameraError);
}

/**
* @brief Есть новый запрос
*/
void ServerClient::request()
{
  QString data =_socket->readAll();
  _requestData +=data;

  int commandEndIndex =_requestData.indexOf("\r\n\r\n");

  if ( commandEndIndex==-1 ) { //-- Команда полностью завершена только после пары \r\n, до этого момента накапливаем
    return;
  }

  //-- Разбираем по строкам
  QStringList dataList =_requestData.split("\r\n");

  _requestData ="";

  //-- Берём первую строку, узнаём команду, исходный юрл и версию ртсп
  QString initLine =dataList.takeAt(0);

  //-- Парсим
  QRegularExpression rxInit("([A-Z_]*)\\s([^\\s]*)\\s(.*)");

  QRegularExpressionMatch rxInitMath =rxInit.match(initLine);
  const QString command =rxInitMath.hasMatch() ? rxInitMath.captured(1) : "UNKNOWN";
  const QUrl reqSource(rxInitMath.captured(2));
  qDebug()<<"Client request"<<_id<<"method:"<<command<<"URL:"<<(reqSource.isValid()? reqSource.toString(QUrl::RemoveUserInfo | QUrl::RemoveQuery | QUrl::RemoveFragment) : "<invalid URL>");

  //-- пришла какая-то фигня, пропускаем
  if ( !rxInitMath.hasMatch() ) { answerError(command, 400, 0, "malformed request or unsupported RTSP version"); return; }

  if ( rxInitMath.captured(3)!="RTSP/1.0" ) { answerError(command, 400, 0, "malformed request or unsupported RTSP version"); return; }

  if ( !reqSource.isValid() ) { answerError(command, 404, 0, "invalid request URL"); return; }

  //-- Парсим параметры строки запроса
  QRegularExpressionMatch rxTrackIDMatch =QRegularExpression("/track/([\\d]*)").match(reqSource.path());
  int trackID =(rxTrackIDMatch.hasMatch())? rxTrackIDMatch.captured(1).toInt() : -1; //-- Айдишник конкретного трека

  //-- Парсим остальные пришедшие строки
  QHash<QString, QString> dataParams; //-- список параметров параметр-значение
  QRegularExpression rxParams("([^:]*):\\s(.*)");

  while (dataList.length()>0) {
    QString paramStr =dataList.takeAt(0);
    QRegularExpressionMatch rxParamsMath =rxParams.match(paramStr);
    if ( rxParamsMath.hasMatch() ) {
      dataParams.insert(rxParamsMath.captured(1), rxParamsMath.captured(2));
    }
  }

  //-- Парсим параметр айдишник запроса
  int cseq =dataParams.value("CSeq", "-1").toInt();
  if ( cseq==-1 ) { answerError(command, 400, 0, "missing CSeq"); return; }

  //-- Айдишник сессии
  uint32_t sessionId =dataParams.value("Session", "-1").toUInt();

  //== Обрабатываем запрос ==//

  if ( command=="OPTIONS" ) { //-- Спрашивают какие запросы мы можем обрабатывать
    answerOPTIONS(cseq);
    return;
  }

  //-- Проверим, залогинен ли пользователь, т.к. дальше без авторизации не обрабатываем никакие команды
  if ( !isActual() ) {
    if ( dataParams.contains("Authorization") ) { //-- Если в заголовках есть "Authorization:", значит нужно распарсить по нему
      QStringList authData =QString(QByteArray::fromBase64(dataParams.value("Authorization").mid(6, -1).toUtf8())).split(':');
      if ( authData.count()!=2 ) { answerError(command, 401, cseq, "authentication required or invalid credentials"); return; }
      if ( !loginUser(authData[0], authData[1]) ) { answerError(command, 401, cseq, "authentication required or invalid credentials"); return; }
    } else { //-- Иначе попробуем взять из URL
      if ( !loginUser(reqSource.userName(), reqSource.password()) ) { answerError(command, 401, cseq, "authentication required or invalid credentials"); return; }
    }
  }

  if ( command=="DESCRIBE" ) { //-- Спрашивают что у нас есть из камер (потоков)
    answerDESCRIBE(cseq, trackID);
    return;
  }

  if ( command=="SETUP" ) { //-- Настраивают поток
    QString transport =dataParams.value("Transport");
    QRegularExpression rxClientPorts("client_port=([\\d]*)-([\\d]*)");
    QRegularExpression rxInterleaved("interleaved=([\\d]*)-([\\d]*)");

    QRegularExpressionMatch rxClientPortsMatch = rxClientPorts.match(transport);
    QRegularExpressionMatch rxInterleavedMatch = rxInterleaved.match(transport);
    bool isTcpTransport =transport.contains("RTP/AVP/TCP", Qt::CaseInsensitive);

    if ( trackID<0 ) { answerError(command, 404, cseq, "missing track ID"); return; }

    //-- Каждый setup это своя сессия
    quint32 sessionId =generateSessionId();
    TSessionInfo sessionInfo;
    sessionInfo.trackId =trackID;
    sessionInfo.blockSize =dataParams.value("Blocksize", QString::number(_server->blockSize())).toUInt(); //-- Максимальный размер пакета, что бы влез в MTU, см. Server_Client_Streamer::onNewPacketAvaliable

    if ( isTcpTransport ) {
      sessionInfo.transport =ServerClientStreamer::TCP;
      if ( rxInterleavedMatch.hasMatch() ) {
        sessionInfo.interleavedRtpChannel =rxInterleavedMatch.captured(1).toInt();
        sessionInfo.interleavedRtcpChannel =rxInterleavedMatch.captured(2).toInt();
      }
    } else {
      if ( !rxClientPortsMatch.hasMatch() ) { answerError(command, 400, cseq, "missing client ports"); return; }
      sessionInfo.transport =ServerClientStreamer::UDP;
      sessionInfo.clientRtpPort =rxClientPortsMatch.captured(1).toInt();
      sessionInfo.clientRtcpPort =rxClientPortsMatch.captured(2).toInt();
    }

    _sessions[sessionId] =sessionInfo;
    answerSETUP(cseq, sessionId);
    return;
  }

  if ( command=="PLAY" ) { //-- Запускают трансляцию потока
    answerPLAY(cseq, sessionId);
    return;
  }

  if ( command=="TEARDOWN" ) { //-- Завершают трансляцию потока
    answerTEARDOWN(cseq, sessionId);
    return;
  }

  if ( command=="ALIVE" ) { //-- Уведомляют, что им всё ещё нужна трансляция
    answerAlive(cseq, sessionId);
    return;
  }

  if ( command=="GET_PARAMETER" ) { //-- Запрашивают какой-то параметр
    answerGETPARAMETER(cseq, sessionId);
    return;
  }

  //TODO: Может быть стоит продолжить обработку _requestData, если commandEndIndex+8 не равен длинне?
}

/**
* @brief Формируем ответ об опциях
* @param cseq - номер запроса
*/
void ServerClient::answerOPTIONS(int cseq)
{
  QByteArray data;
  data.append("Public: OPTIONS, DESCRIBE, SETUP, TEARDOWN, PLAY, PAUSE, ALIVE, GET_PARAMETER, SET_PARAMETER\r\n");
  answer("OPTIONS", 200, cseq, data);
}

/**
* @brief Формируем ответ клиенту об описании возможных камер
* @param cseq
* @param trackId - айдишник конкретного трека, или -1 когда не задан явно
*/
void ServerClient::answerDESCRIBE(int cseq, int trackId)
{
  std::unique_ptr<SDP> sdp(dynamic_cast<SDP*>(_server->_cameras->getTotalSDP(trackId)));
  sdp->origin.creatorName ="Cameron";
  sdp->origin.netType ="IN";
  sdp->origin.host =_server->_host;

  QByteArray sdpData;
  if ( !sdp->make(sdpData) ) { answerError("DESCRIBE", 500, cseq, QString("track=%1: unable to generate SDP").arg(trackId)); return; }

  int sdpSize =sdpData.size();

  sdpData.prepend("\r\n");
  sdpData.prepend(QString("Content-Length: %1\r\n").arg(sdpSize).toUtf8());
  sdpData.prepend("Content-Type: application/sdp\r\n");
  sdpData.prepend(QString("Content-Base: rtsp://%1:%2\r\n").arg(_server->_host.toString()).arg(_server->_port).toUtf8()); //-- Относительно этого адреса будут последующие запросы

  answer("DESCRIBE", 200, cseq, sdpData, 0, false, QString("track=%1 media=%2").arg(trackId).arg(sdp->medias.size()));
}

/**
* @brief Запускаем трансляцию
* @param cseq
* @param sessionId
*/
void ServerClient::answerPLAY(int cseq, uint32_t sessionId)
{
  if ( !checkSessionExists(sessionId) ) { answerError("PLAY", 404, cseq, QString("session=%1: session not found").arg(sessionId)); return; }
  if ( !_streamers.contains(_sessions[sessionId].trackId) ) { answerError("PLAY", 500, cseq, QString("session=%1: streamer not found").arg(sessionId)); return; }

  TServerClientStreamerThread streamer =_streamers.value(_sessions[sessionId].trackId);
  if ( streamer.thread==nullptr ) { answerError("PLAY", 455, cseq, "setup in progress"); return; }
  streamer.thread->start(); //TODO: Может стоит дождаться тут фактического запуска?

  QByteArray data;  
  data.append(QString("Range: npt=0.000-").append("\r\n").toUtf8());

  answer("PLAY", 200, cseq, data, sessionId, true, QString("session=%1 track=%2: start requested").arg(sessionId).arg(_sessions.value(sessionId).trackId));
}

/**
* @brief Убиваем соединение и отвечаем
* @param cseq
* @param sessionId
*/
void ServerClient::answerTEARDOWN(int cseq, uint32_t sessionId)
{
  if ( !checkSessionExists(sessionId) ) { answerError("TEARDOWN", 404, cseq, QString("session=%1: session not found").arg(sessionId)); return; }
  const TSessionInfo session =_sessions.value(sessionId);
  if ( !_streamers.contains(session.trackId) ) { _sessions.remove(sessionId); answerError("TEARDOWN", 500, cseq, QString("session=%1: streamer not found").arg(sessionId)); return; }

  TServerClientStreamerThread streamer =_streamers.value(session.trackId);
  if ( streamer.thread==nullptr ) { answerError("TEARDOWN", 455, cseq, "setup in progress"); return; }
  _sessions.remove(sessionId);
  if ( !streamer.thread->isRunning() && !streamer.thread->isFinished() ) {  //-- После SETUP без PLAY сигнал finished не придёт - освобождаем стример сами
    _streamers.remove(session.trackId);
    delete streamer.streamer;
    streamer.thread->deleteLater();
  } else {
    streamer.thread->quit();
  }

  QByteArray data;
  answer("TEARDOWN", 200, cseq, data, sessionId, true, QString("session=%1 track=%2: stop requested").arg(sessionId).arg(session.trackId));

}

/**
* @brief Готовим соединение
* @param cseq
* @param videoPort
* @param audioPort
* @param se
*/
void ServerClient::answerSETUP(int cseq, uint32_t sessionId)
{

  const TSessionInfo session =_sessions.value(sessionId);

  if ( _streamers.contains(session.trackId) ) { answerError("SETUP", 455, cseq, QString("track=%1: stream already configured or setup in progress").arg(session.trackId)); _sessions.remove(sessionId); return; }

  Camera *camera =static_cast<Camera*>(_server->_cameras->getCam(session.trackId));

  if ( camera==nullptr ){
    answerError("SETUP", 404, cseq, QString("track=%1: camera not found").arg(session.trackId));
    _sessions.remove(sessionId);
    return;
  }

  _streamers.insert(session.trackId, TServerClientStreamerThread());
  if ( !camera->go() ) { _streamers.remove(session.trackId); _sessions.remove(sessionId); answerError("SETUP", 500, cseq, QString("track=%1: unable to start camera").arg(session.trackId)); return; }

  //-- Если будут ошибки с камерой, нужно отреагировать
  connect(camera, &Camera::errored, this, &ServerClient::onCameraErrored, Qt::UniqueConnection);

  //-- Подготавливаем стример клиента и запоминаем его среди всех
  TServerClientStreamerThread &clientStreamer =_streamers[camera->id()];
  QThread *thread =new QThread(this);
  clientStreamer.thread =thread;
  clientStreamer.streamer =new ServerClientStreamer(nullptr, _socket->peerAddress(), session.clientRtpPort, camera->id(), camera->getStreamer());
  clientStreamer.streamer->moveToThread(thread);
  clientStreamer.streamer->setBlockSize(session.blockSize);
  clientStreamer.streamer->setTransport(session.transport, session.interleavedRtpChannel);
  connect(clientStreamer.streamer, &ServerClientStreamer::interleavedPacket, this, &ServerClient::sendInterleavedPacket, Qt::QueuedConnection);

  //-- Как только поток запустится запускаем стример
  connect(thread, &QThread::started, clientStreamer.streamer, &ServerClientStreamer::start);
  //-- Как только стример сам пожелает завершится завершаем сначала поток
  connect(clientStreamer.streamer, &ServerClientStreamer::completed, thread, &QThread::quit);
  connect(thread, &QThread::finished, clientStreamer.streamer, &QObject::deleteLater);
  connect(clientStreamer.streamer, &QObject::destroyed, camera, [camera](){ camera->stop(); });

  const int streamerId =camera->id();
  connect(thread, &QThread::finished, this, [this, thread, streamerId](){
    if ( _streamers.value(streamerId).thread==thread ) { _streamers.remove(streamerId); }
    thread->deleteLater();
  }, Qt::QueuedConnection);

  //-- Отвечаем, что готовы
  QByteArray data;
  if ( session.transport==ServerClientStreamer::TCP ) {
    data.append(QString("Transport: RTP/AVP/TCP;unicast;interleaved=%1-%2\r\n").arg(
      QString::number(session.interleavedRtpChannel),
      QString::number(session.interleavedRtcpChannel)).toUtf8()
    );
  } else {
    data.append(QString("Transport: RTP/AVP;unicast;destination=%1;source=%2;client_port=%3-%4\r\n").arg(
      _socket->peerAddress().toString(),
      _server->_host.toString(),
      QString::number(session.clientRtpPort),
      QString::number(session.clientRtcpPort)).toUtf8()
    );
  }

  const QString transport =(session.transport==ServerClientStreamer::TCP)? QString("TCP channels=%1-%2").arg(session.interleavedRtpChannel).arg(session.interleavedRtcpChannel) : QString("UDP destination=%1 ports=%2-%3").arg(_socket->peerAddress().toString()).arg(session.clientRtpPort).arg(session.clientRtcpPort);
  answer("SETUP", 200, cseq, data, sessionId, true, QString("track=%1 session=%2 %3 blockSize=%4").arg(session.trackId).arg(sessionId).arg(transport).arg(clientStreamer.streamer->blockSize()));
}

void ServerClient::sendInterleavedPacket(int channel, QByteArray packet)
{
  if ( packet.size()>0xFFFF ) { return; }

  QByteArray frame;
  frame.resize(packet.size()+4);
  frame[0] ='$';
  frame[1] =static_cast<char>(channel);
  frame[2] =static_cast<char>((packet.size()>>8)&0xFF);
  frame[3] =static_cast<char>(packet.size()&0xFF);
  std::memcpy(frame.data()+4, packet.constData(), packet.size());
  _socket->write(frame);
}

/**
* @brief Отвечаем на запрос хз чего хз как
* Некоторые плееры используют получение параметра как ALIVE запрос
* @param cseq
*/
void ServerClient::answerGETPARAMETER(int cseq, quint32 sessionId)
{
  if ( !checkSessionExists(sessionId) ) { answerError("GET_PARAMETER", 404, cseq, QString("session=%1: session not found").arg(sessionId)); return; }

  answerAlive(cseq, sessionId, "GET_PARAMETER");
}

/**
* @brief Отлавливаем стример и удаляем из списка
* @param streamID
*/
void ServerClient::streamFinished(int streamID)
{
  qDebug()<<"";
  _streamers.remove(streamID);
}

/**
* @brief Отвечаем на запрос подтверждения, что клиент жив
* @param cseq
*/
void ServerClient::answerAlive(int cseq, uint32_t sessionId, const QString &command)
{
  if ( !checkSessionExists(sessionId) ) { answerError(command, 404, cseq, QString("session=%1: session not found").arg(sessionId)); return; }

  _aliveTimeOverTimer->start();
  QByteArray data;
  answer(command, 200, cseq, data, sessionId, true, QString("session=%1: keepalive accepted").arg(sessionId));
}

/**
* @brief Отсылаем ответ клиенту при ошибке
* @param command
* @param statusCode
* @param cseq
* @param details
*/
void ServerClient::answerError(const QString &command, int statusCode, int cseq, const QString &details)
{
  answer(command, statusCode, cseq, QByteArray(), 0, true, details);
}

/**
* @brief Отсылаем ответ клиенту
* @param statusCode - статус
* @param cseq - номер запроса
* @param data - сам ответ
* @param sessionId - айдишник сессии. Если не нужен, то -1.
* @param lastRN - нужно ли отправлять финальные \r\n
*/
void ServerClient::answer(const QString &command, int statusCode, int cseq, QByteArray data, uint32_t sessionId, bool lastRN, const QString &details)
{
  QString status;
  if ( statusCode==200 || statusCode==1 ) {
    data.prepend(QString("Server: Cameron\r\n").toUtf8());
    data.prepend(QString("CSeq: %1\r\n").arg(cseq).toUtf8());
    status ="200 OK";
    data.prepend(QString("RTSP/1.0 %1\r\n").arg(status).toUtf8());

    if ( sessionId>0 ) {
      data.append(QString("Session: %1;timeout=%2\r\n").arg(
        QString::number(sessionId),
        QString::number(_aliveTimeOverTimer->interval()/1000*0.8) //-- Интервал в секундах и возьмём с небольшим запасом
      ).toUtf8());
    }
  } else {
    data.clear();
    switch ( statusCode ) {
      case 401: { status ="401 Unauthorized"; break; }
      case 400: { status ="400 Bad Request"; break; }
      case 404: { status ="404 Not Found"; break; }
      case 455: { status ="455 Method Not Valid in This State"; break; }
      case 500: { status ="500 Internal Server Error"; break; }
      default: { status ="400 Bad Request"; break; }
    }
    data.append(QString("RTSP/1.0 %1\r\n").arg(status).toUtf8());
    data.append(QString("Server: Cameron\r\n").toUtf8());
    data.append(QString("CSeq: %1\r\n").arg(cseq).toUtf8());
    if ( statusCode==401 ) { data.append(QString("WWW-Authenticate: Basic realm=\"Cameron\"\r\n").toUtf8()); }
  }

  if ( lastRN ) { data.append("\r\n"); }

  qInfo().noquote()<<QString("Client %1 -> %2 CSeq=%3 -> %4 %5").arg(_id).arg(command).arg(cseq).arg(status, details).trimmed();

  _socket->write(data);
}

/**
* @brief Таймер закончил отсчёт, клиент не прислал подтверждение, что он живой.
*/
void ServerClient::aliveTimeOver()
{
  qInfo()<<"";
  emit disconnectRequested(_id, DisconnectReason::Timeout);
}

/**
* @brief Создаём уникальный айдишник сессии
* @return
*/
quint32 ServerClient::generateSessionId()
{
  quint32 sessionId = 0;

  do {
    sessionId = QRandomGenerator::global()->generate();
  } while (sessionId==0 || _sessions.contains(sessionId));

  return sessionId;
}

/**
* @brief Проверяем, есть ли сессия
* @param sessionId
* @return
*/
bool ServerClient::checkSessionExists(quint32 sessionId)
{
  return _sessions.contains(sessionId);
}

/**
* @brief Попробуем залогинить пользователя
* @param uName
* @param uPass
* @return
*/
bool ServerClient::loginUser(QString uName, QString uPass)
{
  if ( isActual() ) { return true; }
  if ( (uName=="") || (uPass=="") ) { qWarning()<<"User name or password not set!"; return false; }
  QString uPassHash = _server->_avaliableUsers.value(uName, "");
  if ( !checkPass(uPass,uPassHash) ) { qWarning()<<"User name or password mismatch!"; return false; }
  if ( !setInfo(uName,uPassHash) ) { qWarning()<<"Unable login user!"; return false; }
  return true;
}
