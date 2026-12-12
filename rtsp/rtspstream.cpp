#include "rtspstream.h"
#include "rtp/rtppacket.h"
#include "rtp/rtppacketh264unitfu.h"
#include "rtp/rtppacketh265unitfu.h"
#include <QDebug>

namespace NS_RSTP {

RTSPStream::RTSPStream(QObject *parent): IQRTSPStream(parent)
{

}

RTSPStream::~RTSPStream()
{
  if ( _socket!=nullptr && _socket->isOpen() ) { _socket->close(); }
}

/**
* @brief Сообщаем о возникшей ошибке
*/
void RTSPStream::goError()
{
  emit errored();
}

/**
* @brief Есть новый фрейм
*/
void RTSPStream::onReadyRead()
{
  while ( _socket->hasPendingDatagrams() ) {
    QByteArray ba(_socket->pendingDatagramSize(), Qt::Uninitialized);
    _socket->readDatagram(ba.data(), ba.size());
    processPacket(std::move(ba));
  }
}

void RTSPStream::processPacket(QByteArray ba)
{
  if ( ba.isEmpty() ) { return; }
  RTPPacket rtpPacket(std::move(ba));
  if ( !rtpPacket.isValid() ) { return; }

  //-- В зависимости от типа создадим соответствующий класс, возьмём мета-информацию, если в пакете она
  RTPPacket *packet =nullptr;
  switch (rtpPacket.payloadType()) {
    case RTPPacket::PT_H264: {
      if ( rtpPacket.isFUUnit() ) {
        packet =new RTPPacketH264UnitFU(std::move(rtpPacket));
      } else {
        packet =new RTPPacketH264(std::move(rtpPacket));
      }
      break;
    }
    case RTPPacket::PT_H265: {
      if ( rtpPacket.isFUUnit() ) {
        packet =new RTPPacketH265UnitFU(std::move(rtpPacket));
      } else {
        packet =new RTPPacketH265(std::move(rtpPacket));
      }
      break;
    }
    default: { //-- Не знаем больше конкретных, отправляем как есть
      packet =new RTPPacket(std::move(rtpPacket));
      break;
    }
  }
  if ( packet==nullptr ) { return; }
  if ( !packet->isValid() ) { delete packet; return; }
  emit newPacketAvaliable(QSharedPointer<IRTPPacket>(packet));
}

/**
* @brief Запускают поток
*/
void RTSPStream::start()
{
  if ( _transport==TCP ) {
    emit connected();
    return;
  }

  if ( _socket==nullptr ) {
    _socket =new QUdpSocket(this);
    connect(_socket, &QUdpSocket::connected, this, &RTSPStream::connected);
    connect(_socket, &QUdpSocket::disconnected, this, &RTSPStream::disconnected);
    connect(_socket, &QUdpSocket::readyRead, this, &RTSPStream::onReadyRead);
  }

  if ( !_socket->bind(_port) ) { //-- По каким-то причинам не удалось создать подключение, генерируем ошибку
    qWarning()<<"Unable bind rtsp_stream socket!";
    goError();
  }

}

/**
* @brief RTSPStream::setPort
* @param port
*/
void RTSPStream::setPort(int port)
{
  _port =port;
}

void RTSPStream::setTransport(Transport transport)
{
  _transport =transport;
}

}
