#include "rtsp.h"
#include <QRegularExpression>
#include <QAuthenticator>
#include "estd/estd.h"
#include "rtsp/rtspchannel.h"

namespace NS_RSTP {

RTSP::RTSP(QObject *parent): QObject(parent), _reqID(0)
{
  _sckConnect =new QTcpSocket(this);
  _sdp =new SDP(this);
  connect(_sckConnect, &QTcpSocket::readyRead, this, &RTSP::onSckConnectReadyRead);
  connect(_sckConnect, &QTcpSocket::connected, this, &RTSP::onSckConnectConnected);
  connect(_sckConnect, &QTcpSocket::disconnected, this, &RTSP::onSckConnectDisconnected);
  connect(_sckConnect, &QAbstractSocket::errorOccurred, this, &RTSP::onSckConnectError);
}

/**
* @brief Начинаем подключение к камере
* @param url
*/
void RTSP::cameraConnect(QString url)
{
  //-- Новое соединение не должно продолжать разбор данных от предыдущего
  _rxBuffer.clear();
  reqHistories.clear();
  _gateway =url;
  _sessionUrl =_gateway;
  qInfo()<<"RTSP camera connect"<<"host:"<<_gateway.host()<<"port:"<<_gateway.port();
  _authenticator.user =_gateway.userName();
  _authenticator.password =_gateway.password();
  _sckConnect->connectToHost(_gateway.host(), _gateway.port(554));
}

/**
* @brief Отключаемся от камеры
*/
void RTSP::cameraDisconnect()
{
  qDeleteAll(_channels);
  _channels.clear();
  _sckConnect->close();
  _rxBuffer.clear();
  reqHistories.clear();
}

/**
* @brief Подконнектится получилось, начинаем общение
*/
void RTSP::onSckConnectConnected()
{
  qInfo()<<"Camera socket connected";
  //-- Первым дело запрашиваем, какие комманды поддерживаются
  options();
}

/**
* @brief Запросим камеру о доступных командах
*/
void RTSP::options()
{
  qInfo()<<"RTSP options";
  THeaders headers;
  int r =send(OPTIONS, headers, -1);
  if ( r!=0 ) { emit errored(); return; }
}

/**
* @brief Запросим камеру о доступных каналах и их свойствах
*/
void RTSP::describe()
{
  qInfo()<<"RTSP describe";
  THeaders headers;
  int r =send(DESCRIBE, headers, -1);
  if ( r!=0 ) { emit errored(); return; }
}

/**
* @brief Пришёл ответ от камеры на наш запрос
*
*/
void RTSP::onSckConnectReadyRead()
{
  _rxBuffer +=_sckConnect->readAll();

  while ( !_rxBuffer.isEmpty() ) {
    if ( _rxBuffer.at(0)=='$' ) {
      if ( _rxBuffer.size()<4 ) { return; }

      const uint8_t channel =static_cast<uint8_t>(_rxBuffer.at(1));
      const uint16_t packetSize =(static_cast<uint8_t>(_rxBuffer.at(2))<<8) | static_cast<uint8_t>(_rxBuffer.at(3));
      if ( _rxBuffer.size()<packetSize+4 ) { return; }

      QByteArray packet =_rxBuffer.mid(4, packetSize);
      _rxBuffer.remove(0, packetSize+4);
      emit interleavedPacket(channel, packet);
      continue;
    }

    const int headersEndIndex =_rxBuffer.indexOf("\r\n\r\n");
    if ( headersEndIndex<0 ) { return; }

    const int headersSize =headersEndIndex+4;
    const QByteArray headersData =_rxBuffer.left(headersSize);
    int contentLength =0;
    QRegularExpression contentLengthRx("\\r\\nContent-Length:\\s*(\\d+)\\r\\n", QRegularExpression::CaseInsensitiveOption);
    QRegularExpressionMatch contentLengthMatch =contentLengthRx.match(QString::fromUtf8(headersData));
    if ( contentLengthMatch.hasMatch() ) { contentLength =contentLengthMatch.captured(1).toInt(); }

    if ( _rxBuffer.size()<headersSize+contentLength ) { return; }

    QByteArray responseData =_rxBuffer.left(headersSize+contentLength);
    _rxBuffer.remove(0, headersSize+contentLength);
    processResponse(responseData);
  }
}

void RTSP::processResponse(const QByteArray &responseData)
{
  qInfo()<<"RTSP answer"<<responseData;
  if ( responseData.left(RTSPVERSION.length())!=RTSPVERSION ) { qWarning()<<"Unknown protocol!"; return; }

  THeaders respHeaders; //-- Заголовки
  QByteArray respBody; //-- Тело запроса

  //-- Найдём где у нас заголовки кончаются
  uint32_t headersEndIndex =responseData.indexOf("\r\n\r\n")+4;

  //-- Разбираем заголовки
  QByteArray headerName ="status", curBuf; //-- После версии сразу идёт статус, для него нет значения заголовка, так что делаем явно
  for (uint32_t i=RTSPVERSION.length()+1; i<headersEndIndex; ++i) { //-- Пропускаем версию и начинаем разбор
    if ( responseData[i]=='\r' && responseData[i+1]=='\n' ) { if ( !curBuf.isEmpty() ) { respHeaders.append({headerName.toLower(), curBuf}); } headerName.clear(); curBuf.clear(); i++; continue; }
    if ( responseData[i]==':' && headerName.isEmpty() ) { headerName =curBuf; curBuf.clear(); if ( responseData[i+1]==' ' ) { ++i; } continue; }
    curBuf.push_back(responseData[i]);
  }

  //-- Оставшееся после заголовков до конца это тело
  respBody =responseData.mid(headersEndIndex, -1);

  //-- Проверим наличие обязательных полей и значения
  auto cseqIt =std::find_if(respHeaders.begin(), respHeaders.end(), CompareFirst<QString, QString>("cseq"));
  auto statusIt =std::find_if(respHeaders.begin(), respHeaders.end(), CompareFirst<QString, QString>("status"));

  if ( cseqIt==respHeaders.end() ) { qWarning()<<"Has no Cseq param!"; emit errored(); return; }

  //-- Нужно узнать на какой запрос этот ответ
  ReqHistory historyReq;
  uint32_t cseq =cseqIt->second.toInt();
  if ( !reqHistories.contains(cseq) ) { qWarning()<<"There was no request Cseq"<<cseq; emit errored(); return; }
  historyReq =reqHistories.take(cseq);

  if ( statusIt->second!="200 OK" ) {
    if ( statusIt->second=="401 Unauthorized" ) {
     //_authenticator.parseHttpResponse(respHeaders, false, _gateway.host());
     _authenticator.parseHttpResponse(QHttpHeaders::fromListOfPairs(respHeaders), false, _gateway.host());
     if ( _authenticator.phase==QAuthenticatorPrivate::Invalid ) { qWarning()<<"Unable parse WWW-Authenticate"; emit errored(); return; }
     options(); //-- В любом случае заново запрашиваем опции что бы начать уже с авторизацией
     return;
    }
    //-- Не знаем больше что делать при этом статусе, вываливаемся в ошибку
    emit errored();
    return;
  }

  //-- Реагируем на команды
  switch (historyReq.method) {
    case OPTIONS: {
      describe();
      break;
    }
    case DESCRIBE: { //-- Парсим каналы
      QUrl sdpBase =_gateway;
      //-- Адреса треков разрешаются относительно Content-Base, Content-Location или URL запроса
      for (const QByteArray &name : {QByteArray("content-base"), QByteArray("content-location")}) {
        auto it =std::find_if(respHeaders.begin(), respHeaders.end(), [&name](const THeader &header){ return header.first==name; });
        if ( it!=respHeaders.end() ) {
          sdpBase =_gateway.resolved(QUrl::fromEncoded(it->second.trimmed()));
          break;
        }
      }
      //-- Распарсим sdp данные
      if ( !_sdp->parse(respBody) ) { qWarning()<<"Unable parse SDP!"; return; }
      _sessionUrl =_gateway;
      const auto control =_sdp->origin.attribytes.value("control");
      if ( control && !control->value.isEmpty() ) {
        _sessionUrl =(control->value=="*")? sdpBase : sdpBase.resolved(QUrl(control->value));
      }
      qDebug()<<"SDP channels count"<<_sdp->medias.length();
      for (int i=0; i<_sdp->medias.length(); ++i) {
        SDP::sMedia *media =_sdp->medias.at(i);
        QUrl controlUrl =_gateway;
        const auto mediaControl =media->attribytes.value("control");
        if ( mediaControl && !mediaControl->value.isEmpty() && mediaControl->value!="*" ) {
          controlUrl =sdpBase.resolved(QUrl(mediaControl->value));
        }
        RTSP_Channel *channel =new RTSP_Channel(this, media, controlUrl);
        //-- Отлавливаем события
        connect(channel, &RTSP_Channel::errored, this, &RTSP::errored);
        _channels.append(channel);
      }
      emit connected();
      break;
    }
    case NONE: {
      break;
    }
    default: {
      //-- Конкретные действия отдаём на обработку самому каналу
      if ( historyReq.channel<0 )  { emit errored(); return; }
      int r =_channels.at(historyReq.channel)->onRTSPReply(historyReq.method, respHeaders);
      if ( r!=0 ) { emit errored(); return; }
      break;
    }
  }
}

/**
* @brief Подготавливаем и отправляем запрос к камере
* @param method
* @param params
* @param channel
* @param url - Заданный URL, если не совпадает с _gateway
* @return
*/
int RTSP::send(METHODS method, const THeaders &headers, uint16_t channel, const QUrl &url)
{
  QString sMethod;
  switch (method) {
    case OPTIONS: { sMethod ="OPTIONS"; break; }
    case DESCRIBE: { sMethod ="DESCRIBE"; break; }
    case SETUP: { sMethod ="SETUP"; break; }
    case PLAY: { sMethod ="PLAY"; break; }
    case GET_PARAMETER: { sMethod ="GET_PARAMETER"; break; }
    case TEARDOWN: { sMethod ="TEARDOWN"; break; }
    case ALIVE: { sMethod ="GET_PARAMETER"; break; } //-- Не хотят некоторые камеры воспринимать ALIVE, а вот GET_PARAMETER проходит
    default: { qWarning()<<"Unsupported method!"; return -1; }
  }

  _reqID++;

  const QUrl requestUrl =url.isEmpty()? _gateway : url;
  const QByteArray requestUri =requestUrl.toEncoded(QUrl::RemoveUserInfo | QUrl::RemoveFragment);

  //-- Запишем базовую необходимую инфу
  _sckConnect->write(sMethod.toUtf8()+" "+requestUri+" RTSP/1.0\r\n");
  _sckConnect->write(QString("CSeq: %1\r\n").arg(_reqID).toUtf8());
  _sckConnect->write(QString("User-Agent: %1\r\n").arg("QRTSP").toUtf8());
  if ( _authenticator.method!=QAuthenticatorPrivate::Method::None ) {
    _sckConnect->write(QString("Authorization: %1\r\n").arg(_authenticator.calculateResponse(sMethod.toUtf8(), requestUri, _gateway.host())).toUtf8());
  }

  //-- Пробегаемся по всем параметрам и добавляем к запросу
  foreach(const THeader &header, headers) {
    _sckConnect->write(QString("%1: %2\r\n").arg(header.first).arg(header.second).toUtf8());
  }

  //-- Заканчиваем пустой строкой
  _sckConnect->write("\r\n");

  //-- Запишем в историю
  reqHistories.insert(_reqID, ReqHistory(method, channel));

  //-- Всё ок
  return 0;
}

/**
* @brief Отдаём количество каналов
* @return
*/
int RTSP::channelsCount()
{
  return _channels.count();
}

/**
* @brief Отдаём конкретный канал
* @param id
* @return
*/
RTSP_Channel *RTSP::getChannel(int id)
{
  return (id<channelsCount()) ? _channels[id] : nullptr;
}

void RTSP::onSckConnectDisconnected()
{
  qInfo()<<"Camera socket disconnected";
  emit disconnected();
}

void RTSP::onSckConnectError(QAbstractSocket::SocketError)
{
  qWarning()<<"Camera socket error: "<< _sckConnect->errorString();
  emit errored();
}


RTSP::~RTSP()
{
  qDebug()<<"";
  cameraDisconnect();
  _sckConnect->deleteLater();
}

}
