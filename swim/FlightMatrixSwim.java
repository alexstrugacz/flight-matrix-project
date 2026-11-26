import com.solacesystems.jms.SolConnectionFactory;
import com.solacesystems.jms.SupportedProperty;
import java.nio.charset.StandardCharsets;
import java.util.Base64;
import java.util.Hashtable;
import javax.jms.BytesMessage;
import javax.jms.Connection;
import javax.jms.Message;
import javax.jms.MessageConsumer;
import javax.jms.Session;
import javax.jms.TextMessage;
import javax.naming.Context;
import javax.naming.InitialContext;

class FlightMatrixSwim {
    private static final int MAX_MESSAGE_BYTES = 2_000_000;

    public static void main(String[] args) {
        try {
            receive();
        } catch (Exception error) {
            // The broker exceptions can include private connection settings.
            System.err.println("SWIM JMS receiver stopped (" + error.getClass().getSimpleName() + ")");
            System.exit(1);
        }
    }

    private static void receive() throws Exception {
        String url = setting("URL");
        if (!url.startsWith("tcps://")) {
            throw new IllegalArgumentException("Expected a TLS broker URL");
        }
        Hashtable<String, Object> environment = new Hashtable<>();
        environment.put(Context.INITIAL_CONTEXT_FACTORY, "com.solacesystems.jndi.SolJNDIInitialContextFactory");
        environment.put(Context.PROVIDER_URL, url);
        environment.put(Context.SECURITY_PRINCIPAL, setting("USERNAME"));
        environment.put(Context.SECURITY_CREDENTIALS, setting("PASSWORD"));
        environment.put(SupportedProperty.SOLACE_JMS_VPN, setting("VPN"));
        environment.put(SupportedProperty.SOLACE_JMS_COMPRESSION_LEVEL, 6);
        environment.put(SupportedProperty.SOLACE_JMS_SSL_VALIDATE_CERTIFICATE, true);
        var trustStore = FlightMatrixSwim.class.getClassLoader().getResource("cacerts");
        if (trustStore != null) {
            environment.put(SupportedProperty.SOLACE_JMS_SSL_TRUST_STORE, trustStore.toExternalForm());
        }

        Context context = new InitialContext(environment);
        try {
            var factory = (SolConnectionFactory) context.lookup(setting("FACTORY"));
            var queue = (javax.jms.Queue) context.lookup(setting("QUEUE"));
            factory.setCompressionLevel(6);
            factory.setSSLValidateCertificate(true);
            factory.setSSLValidateCertificateHost(true);
            factory.setConnectRetries(2);
            factory.setReconnectRetries(3);

            try (Connection connection = factory.createConnection();
                 Session session = connection.createSession(false, Session.AUTO_ACKNOWLEDGE);
                 MessageConsumer consumer = session.createConsumer(queue)) {
                connection.start();
                while (true) {
                    byte[] body = body(consumer.receive());
                    if (body != null) {
                        System.out.println(Base64.getEncoder().encodeToString(body));
                    }
                }
            }
        } finally {
            context.close();
        }
    }

    private static byte[] body(Message message) throws Exception {
        if (message instanceof TextMessage text) {
            String value = text.getText();
            if (value != null && value.length() <= MAX_MESSAGE_BYTES) {
                byte[] encoded = value.getBytes(StandardCharsets.UTF_8);
                return encoded.length <= MAX_MESSAGE_BYTES ? encoded : null;
            }
        } else if (message instanceof BytesMessage bytes && bytes.getBodyLength() <= MAX_MESSAGE_BYTES) {
            byte[] body = new byte[(int) bytes.getBodyLength()];
            return bytes.readBytes(body) == body.length ? body : null;
        }
        return null;
    }

    private static String setting(String name) {
        String value = System.getenv("FLIGHT_MATRIX_SWIM_" + name);
        if (value == null || value.isBlank()) {
            throw new IllegalArgumentException("Missing SWIM connection setting");
        }
        return value;
    }
}
