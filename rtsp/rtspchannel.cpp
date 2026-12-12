#include "rtspchannel.h"
#include "rtsp.h"
#include "estd/estd.h"
#include <QDebug>

namespace NS_RSTP {

RTSP_Channel::RTSP_Channel(RTSP *rtsp, SDP::sMedia *media, const QUrl &controlUrl): QObject(rtsp), _rtsp(rtsp), _id(_rtsp->channelsCount()), _sdpMedia(media), _controlUrl(controlUrl)
{
  qDebug()<<"RTSP_Channel created!";

  _streamer =new RTSPStream();
  _streamerThread =new QThread(this);
  _streamer->moveToThread(_streamerThread);

  //-- Как только поток запустится запускаем стример
  connect(_streamerThread, &QThread::started, _streamer, &RTSPStream::start);
  //-- Как только стример сам пожелает завершится завершаем сначала поток
  connect(_streamer, &RTSPStream::completed, _streamerThread, &QThread::quit);

  connect(_streamer, &RTSPStream::connected, this, &RTSP_Channel::connected, Qt::QueuedConnection);
  connect(_streamer, &RTSPStream::disconnected, this, &RTSP_Channel::disconnected, Qt::QueuedConnection);
  connect(_streamer, &RTSPStream::errored, this, &RTSP_Channel::onStreamError, Qt::QueuedConnection);
  connect(_rtsp, &RTSP::interleavedPacket, _streamer, [this](int channel, QByteArray packet){
    if ( !isTcpTransport() || channel!=id()*2 ) { return; }
    _streamer->processPacket(std::move(packet));
  }, Qt::QueuedConnection);

  _aliveTimer =new QTimer(this);
  _aliveTimer->setInterval(50000);
  connect(_aliveTimer, &QTimer::timeout, this, &RTSP_Channel::alive);
}

/**
* @brief Устанавливаем соединение
* @param port
*/
void RTSP_Channel::setup(int port)
{
  qInfo()<<"setup"<<port;
  _streamer->setPort(port);
  _streamer->setTransport(_transport);

  RTSP::THeaders headers;
  if ( isTcpTransport() ) {
    headers.append(qMakePair("Transport", QString("RTP/AVP/TCP;unicast;interleaved=%1-%2").arg(id()*2).arg(id()*2+1).toUtf8()));
  } else {
    headers.append(qMakePair("Transport", QString("RTP/AVP;unicast;client_port=%1-%2").arg(port).arg(port+1).toUtf8()));
  }
  int r =_rtsp->send(RTSP::SETUP, headers, id(), _controlUrl);
  if ( r!=0 ) { emit errored(); return; }
}

void RTSP_Channel::setTransport(RTSPStream::Transport transport)
{
  _transport =transport;
  _streamer->setTransport(transport);
}

/**
* @brief Начинаем воспроизведение
*/
void RTSP_Channel::play()
{
  qInfo()<<"play";
  if ( _aliveTimer->isActive() ) { return; } //-- Мы уже запущены
  _alived = true;
  _aliveTimer->start();
  _streamerThread->start(QThread::NormalPriority);

  RTSP::THeaders headers;
  headers.append(qMakePair("Session", session()));
  headers.append(qMakePair("Range", "npt=0.000-"));
  int r =_rtsp->send(RTSP::PLAY, headers, id(), _rtsp->_sessionUrl);
  if ( r!=0 ) { emit errored(); return; }
}

/**
* @brief Отсылаем запрос как подтверждение, что мы ещё живы
*/
void RTSP_Channel::alive()
{
  qInfo()<<"alive";

  //-- Если с момента предыдущего запроса не было подтверждения ответа, то значит, что умерли (сеть или хз)
  if ( !_alived ) { _aliveTimer->stop(); emit errored(); return; }
  _alived =false;

  RTSP::THeaders headers;
  headers.append(qMakePair("Session", session()));
  int r =_rtsp->send(RTSP::ALIVE, headers, id(), _rtsp->_sessionUrl);
  if ( r!=0 ) { emit errored(); return; }
}

/**
* @brief Возникла ошибка с принимающим потоком
*/
void RTSP_Channel::onStreamError()
{
  qDebug()<<"";
  emit errored();
}

/**
* @brief Отсылаем запрос на завершение вещания
*/
void RTSP_Channel::teardown()
{
  if ( _streamerThread->isRunning() ) {
    _streamerThread->quit();
    _streamerThread->wait();
  }

  //-- Если мы не запущены (ошибка или вообще не запускались), дальше делать нечего
  if ( !_aliveTimer->isActive() ) { return; }
  qInfo()<<"teardown";

  _aliveTimer->stop();  

  RTSP::THeaders headers;
  headers.append(qMakePair("Session", session()));
  int r =_rtsp->send(RTSP::TEARDOWN, headers, id(), _rtsp->_sessionUrl);
  if ( r!=0 ) { emit errored(); return; }
  emit toTeardown(id());
}

/**
* @brief Пришёл ответ на запрос
* @param method
* @param headers
*/
int RTSP_Channel::onRTSPReply(RTSP::METHODS method, RTSP::THeaders headers)
{
  switch (method) {
    case RTSP::SETUP: {
      //-- Из ответа берём идентификатор сессии без параметров вроде timeout
      auto sessionIt =std::find_if(headers.begin(), headers.end(), CompareFirst<QByteArray, QByteArray>("session"));
      if ( sessionIt==headers.end() ) { qWarning()<<"Has no session value!"; return -1; }
      QList<QByteArray> sessionInfo =sessionIt->second.split(';');
      _session =sessionInfo.at(0).trimmed();
      if ( _session.isEmpty() ) { qWarning()<<"Empty session value!"; return -1; }
      emit setuped();
      break;
    }
    case RTSP::PLAY: {
      emit played();
      break;
    }
    case RTSP::TEARDOWN: {
      emit teardowned();
      break;
    }
    case RTSP::GET_PARAMETER:
    case RTSP::ALIVE: {
      _alived =true;
      emit alived();
      break;
    }
    default: { return -2; } //-- Мы другого пока что не умеем
  }

  return 0;
}

int RTSP_Channel::id()
{
  return _id;
}

QByteArray RTSP_Channel::session()
{
  return _session;
}

SDP::sMedia *RTSP_Channel::sdpMedia()
{
  return _sdpMedia;
}

RTSPStream *RTSP_Channel::getStreamer()
{
  return _streamer;
}

bool RTSP_Channel::isTcpTransport() const
{
  return _transport==RTSPStream::TCP;
}

RTSP_Channel::~RTSP_Channel()
{
  teardown();
  _streamerThread->deleteLater();
  delete _streamer; //-- Поток уже остановлен, так что сразу удаляемся
  qDebug()<<"";
}

}
